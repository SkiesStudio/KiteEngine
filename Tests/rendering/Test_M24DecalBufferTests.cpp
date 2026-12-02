#include <Kite/AssetSerializer.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define M24_DBUF_CHECK(cond, msg)                                                              \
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

    std::vector<glm::vec4> ReadbackRGBA8(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t* row = ptr + static_cast<size_t>(y) * rowPitch;
            for (uint32_t x = 0u; x < w; ++x) {
                const uint8_t* p = row + x * 4u;
                out[static_cast<size_t>(y) * w + x] = {
                    p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f
                };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(ptr + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint16_t* p = row + x * 4u;
                out[static_cast<size_t>(y) * w + x] = {
                    HalfToFloat(p[0]), HalfToFloat(p[1]), HalfToFloat(p[2]), HalfToFloat(p[3])
                };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<uint32_t> ReadbackR32UInt(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<uint32_t> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(ptr + static_cast<size_t>(y) * rowPitch);
            std::memcpy(out.data() + static_cast<size_t>(y) * w, row, rawRow);
        }
        rb.Unmap();
        return out;
    }

    std::vector<float> ReadbackR32Float(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<float> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const float*>(ptr + static_cast<size_t>(y) * rowPitch);
            std::memcpy(out.data() + static_cast<size_t>(y) * w, row, rawRow);
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec2> ReadbackRG16F(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec2> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(ptr + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint16_t* p = row + x * 2u;
                out[static_cast<size_t>(y) * w + x] = { HalfToFloat(p[0]), HalfToFloat(p[1]) };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<float> ReadbackDepthD32(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::DepthStencilRead) {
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
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        region.planes = nri::PlaneBits::DEPTH;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        {
            RHIBarrierGroup toOrig;
            RHITextureBarrier b(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
            b.Planes = nri::PlaneBits::DEPTH;
            toOrig.AddTexture(b);
            cmd.PipelineBarrier(toOrig);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<float> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const float*>(ptr + static_cast<size_t>(y) * rowPitch);
            std::memcpy(out.data() + static_cast<size_t>(y) * w, row, rawRow);
        }
        rb.Unmap();
        return out;
    }

    float MeanRGBDiff(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
        if (a.size() != b.size() || a.empty()) return 999.0f;
        double sum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            sum += std::abs(a[i].r - b[i].r) + std::abs(a[i].g - b[i].g) + std::abs(a[i].b - b[i].b);
        }
        return static_cast<float>(sum / (3.0 * static_cast<double>(a.size())));
    }

    bool ProjectWorldPoint(const PerspectiveCamera& cam, uint32_t w, uint32_t h, const glm::vec3& wp, uint32_t& outX, uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(w - 1u, static_cast<uint32_t>(u * static_cast<float>(w)));
        outY = std::min(h - 1u, static_cast<uint32_t>(v * static_cast<float>(h)));
        return true;
    }

    std::shared_ptr<RHIViewTargets> BuildTargetsForSettings(const RHIDevice& device,
                                                            const SceneRenderSettings& reqSettings,
                                                            uint32_t width,
                                                            uint32_t height,
                                                            RHITextureFormat colorFmt = RHITextureFormat::RGBA8_UNORM,
                                                            bool useTransientIntermediates = false) {
        const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
        ViewTargetContract::ViewTargetPolicyInput ti{};
        ti.Width = width;
        ti.Height = height;
        ti.ColorFormat = colorFmt;
        ti.DepthFormat = RHITextureFormat::D32_FLOAT;
        ti.EnableDepth = true;
        ti.OwnPrimary = false;
        ti.IsSubCapture = false;
        ti.WantsSubsurface = false;
        RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
        desc.UseTransientIntermediates = useTransientIntermediates;
        auto vt = std::make_shared<RHIViewTargets>();
        if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) {
            return nullptr;
        }
        return vt;
    }

    bool WriteSplitAlphaTGA(const std::filesystem::path& path) {
        constexpr uint16_t kDim = 16u;
        std::array<uint8_t, 18> hdr{};
        hdr[2] = 2u; // Uncompressed true-color
        hdr[12] = static_cast<uint8_t>(kDim & 0xFFu);
        hdr[13] = static_cast<uint8_t>((kDim >> 8u) & 0xFFu);
        hdr[14] = static_cast<uint8_t>(kDim & 0xFFu);
        hdr[15] = static_cast<uint8_t>((kDim >> 8u) & 0xFFu);
        hdr[16] = 32u;
        hdr[17] = 0x08u; // Bottom-left origin (y=0 -> v=0, y=kDim-1 -> v=1)

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        for (uint16_t y = 0u; y < kDim; ++y) {
            // Lower half (y < kDim/2, v < 0.5) discarded (alpha=0); upper half (y >= kDim/2) opaque (alpha=255)
            const uint8_t alpha = (y >= (kDim / 2u)) ? 255u : 0u;
            for (uint16_t x = 0u; x < kDim; ++x) {
                const uint8_t px[4] = { 40u, 220u, 90u, alpha }; // BGRA
                f.write(reinterpret_cast<const char*>(px), 4);
            }
        }
        return f.good();
    }

    MaterialGraphDocument MakeCutoutTexturedGraphDoc(const std::string& name,
                                                      uint64_t identity,
                                                      const std::string& tgaAssetPath) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = "Cutout";
        doc.CullMode = "None";
        doc.DepthWrite = true;
        if (!doc.Nodes.empty()) {
            if (const auto* def = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                def && !def->Signatures.empty()) {
                doc.Nodes[0].Inputs.clear();
                for (const auto& pin : def->Signatures.back().Inputs) {
                    doc.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            }
        }

        MaterialGraphNode uvNode{};
        uvNode.ID = 2u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
        doc.Nodes.push_back(std::move(uvNode));

        MaterialGraphNode texNode{};
        texNode.ID = 3u;
        texNode.Type = "SampleTexture2D";
        texNode.Properties.push_back({ "texturePath", tgaAssetPath, {} });
        texNode.Properties.push_back({ "colorSpace", std::string("sRGB"), {} });
        texNode.Properties.push_back({ "sampler", std::string("PointClamp"), {} });
        texNode.Properties.push_back({ "fallback", std::string("Error"), {} });
        MaterialGraphPin uvIn{};
        uvIn.Name = "uv";
        uvIn.Type = MaterialValueType::Float2;
        uvIn.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
        texNode.Inputs.push_back(std::move(uvIn));
        texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
        texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
        texNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
        doc.Nodes.push_back(std::move(texNode));

        doc.Connections.push_back({ { 2u, "uv" }, { 3u, "uv" }, {} });
        doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "BaseColor" }, {} });
        doc.Connections.push_back({ { 3u, "a" }, { 1u, "Opacity" }, {} });
        return doc;
    }

    MaterialGraphDocument MakeBindlessOpaqueGraphDoc(const std::string& name, uint64_t identity) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        MaterialGraphNode uvNode{};
        uvNode.ID = 2u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
        doc.Nodes.push_back(std::move(uvNode));

        MaterialGraphNode texNode{};
        texNode.ID = 3u;
        texNode.Type = "SampleTexture2D";
        texNode.Properties.push_back({ "texturePath", std::string("assets/materials/reference/textures/carbon_weave.tga"), {} });
        texNode.Properties.push_back({ "colorSpace", std::string("sRGB"), {} });
        texNode.Properties.push_back({ "sampler", std::string("LinearRepeat"), {} });
        texNode.Properties.push_back({ "fallback", std::string("White"), {} });
        MaterialGraphPin uvIn{};
        uvIn.Name = "uv";
        uvIn.Type = MaterialValueType::Float2;
        uvIn.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
        texNode.Inputs.push_back(std::move(uvIn));
        texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
        texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
        texNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
        doc.Nodes.push_back(std::move(texNode));

        doc.Connections.push_back({ { 2u, "uv" }, { 3u, "uv" }, {} });
        doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "BaseColor" }, {} });
        return doc;
    }

    std::shared_ptr<RHISkinnedMesh> MakeSkinnedCube(float halfExtent) {
        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        struct FaceSpec { glm::vec3 n, t, u, v; };
        const std::array<FaceSpec, 6> faces = {{
            { { 0, 0, 1}, { 1, 0, 0}, { 1, 0, 0}, { 0, 1, 0} },
            { { 0, 0,-1}, {-1, 0, 0}, {-1, 0, 0}, { 0, 1, 0} },
            { { 1, 0, 0}, { 0, 0,-1}, { 0, 0,-1}, { 0, 1, 0} },
            { {-1, 0, 0}, { 0, 0, 1}, { 0, 0, 1}, { 0, 1, 0} },
            { { 0, 1, 0}, { 1, 0, 0}, { 1, 0, 0}, { 0, 0,-1} },
            { { 0,-1, 0}, { 1, 0, 0}, { 1, 0, 0}, { 0, 0, 1} },
        }};
        for (const auto& f : faces) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            const std::array<glm::vec2, 4> corners = {{ {-1,-1}, {1,-1}, {1,1}, {-1,1} }};
            const std::array<glm::vec2, 4> uvs = {{ {0,0}, {1,0}, {1,1}, {0,1} }};
            for (int c = 0; c < 4; ++c) {
                RHISkinnedVertex3D v{};
                v.Position = (f.n + f.u * corners[c].x + f.v * corners[c].y) * halfExtent;
                v.Normal = f.n;
                v.Tangent = glm::vec4(f.t, 1.0f);
                v.TexCoord = uvs[c];
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                verts.push_back(v);
            }
            indices.insert(indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });
        }
        const std::vector<RHISkinnedSubmesh> submeshes = {{
            "Body", "slot_0", 0u, 0u, static_cast<uint32_t>(indices.size()),
            0u, static_cast<uint32_t>(verts.size()),
            glm::vec3(-halfExtent), glm::vec3(halfExtent)
        }};
        auto mesh = std::make_shared<RHISkinnedMesh>();
        if (!mesh->Init(verts, indices, submeshes, "M24Stage1SkinnedCube")) return nullptr;
        return mesh;
    }

    RenderDecalVolume MakeWorldDecal(uint32_t entityID, const glm::vec3& center, const glm::vec3& extent) {
        RenderDecalVolume d{};
        d.EntityID = entityID;
        d.StableUUID = entityID;
        d.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), center), extent);
        d.WorldToLocal = glm::inverse(d.WorldTransform);
        d.BoundsCenter = center;
        d.BoundsRadius = 0.5f * glm::length(extent);
        d.FadeDistance = 200.0f;
        d.FadeRange = 20.0f;
        d.SortOrder = 1;
        d.Priority = 1;
        d.LayerMask = 0xFFFFFFFFu;
        return d;
    }

    bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        return f.good();
    }

    template <typename PixelFn>
    bool WriteCustomTGA(const std::filesystem::path& path, uint16_t width, uint16_t height, PixelFn&& fn) {
        std::array<uint8_t, 18> hdr{};
        hdr[2] = 2u; // Uncompressed true-color
        hdr[12] = static_cast<uint8_t>(width & 0xFFu);
        hdr[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        hdr[14] = static_cast<uint8_t>(height & 0xFFu);
        hdr[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        hdr[16] = 32u;
        hdr[17] = 0x08u; // Bottom-left origin (y=0 -> v=0, y=height-1 -> v=1)

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        for (uint16_t y = 0u; y < height; ++y) {
            for (uint16_t x = 0u; x < width; ++x) {
                const std::array<uint8_t, 4> rgba = fn(x, y, width, height);
                const uint8_t bgra[4] = { rgba[2], rgba[1], rgba[0], rgba[3] };
                f.write(reinterpret_cast<const char*>(bgra), 4);
            }
        }
        return f.good();
    }

    float SRGBToLinearChannel(float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    float SmoothStepCPU(float edge0, float edge1, float x) {
        if (std::abs(edge1 - edge0) <= 1e-6f) {
            return (x >= edge1) ? 1.0f : 0.0f;
        }
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    glm::vec3 SafeNormalizeCPU(const glm::vec3& v, const glm::vec3& fallback) {
        const float lenSq = glm::dot(v, v);
        if (lenSq > 1e-12f && std::isfinite(lenSq)) {
            return v * (1.0f / std::sqrt(lenSq));
        }
        return fallback;
    }

    uint32_t HashDecalUintCPU(uint32_t x) {
        x ^= x >> 16;
        x *= 0x7feb352du;
        x ^= x >> 15;
        x *= 0x846ca68bu;
        x ^= x >> 16;
        return x;
    }

    uint32_t HashQuantizedVec4CPU(const glm::vec4& v) {
        auto qComponent = [](float c) -> uint32_t {
            const float scaled = std::clamp(c, -16384.0f, 16384.0f) * 1024.0f;
            const int32_t qi = static_cast<int32_t>(std::floor(scaled + 0.5f));
            return static_cast<uint32_t>(qi);
        };
        uint32_t h = qComponent(v.x);
        h = HashDecalUintCPU(h ^ qComponent(v.y));
        h = HashDecalUintCPU(h ^ qComponent(v.z));
        h = HashDecalUintCPU(h ^ qComponent(v.w));
        return h;
    }

    uint32_t HashDecalCorrespondenceSeedCPU(const RenderDecalVolume& decal, uint32_t stableKey) {
        const uint64_t stableUuid = static_cast<uint64_t>(decal.StableUUID);
        uint64_t h = (stableUuid != 0ull)
            ? stableUuid
            : (static_cast<uint64_t>(decal.EntityID) | (static_cast<uint64_t>(stableKey + 1u) << 32u));
        h ^= (h >> 33u);
        h *= 0xff51afd7ed558ccduLL;
        h ^= (h >> 33u);
        h *= 0xc4ceb9fe1a85ec53uLL;
        h ^= (h >> 33u);
        const uint32_t out = static_cast<uint32_t>(h ^ (h >> 32u));
        return out != 0u ? out : 1u;
    }

    void RayFromPixelCenter(const PerspectiveCamera& cam,
                            uint32_t width,
                            uint32_t height,
                            uint32_t px,
                            uint32_t py,
                            glm::vec3& outOrigin,
                            glm::vec3& outDir) {
        const glm::mat4 invVP = glm::inverse(cam.GetViewProjectionMatrixZO());
        const float ndcX = ((static_cast<float>(px) + 0.5f) / static_cast<float>(width)) * 2.0f - 1.0f;
        const float ndcY = 1.0f - ((static_cast<float>(py) + 0.5f) / static_cast<float>(height)) * 2.0f;
        const glm::vec4 hNear = invVP * glm::vec4(ndcX, ndcY, 0.0f, 1.0f);
        const glm::vec4 hFar = invVP * glm::vec4(ndcX, ndcY, 0.8f, 1.0f);
        const glm::vec3 pNear = glm::vec3(hNear) / hNear.w;
        const glm::vec3 pFar = glm::vec3(hFar) / hFar.w;
        outOrigin = cam.GetPosition();
        outDir = glm::normalize(pFar - pNear);
    }

    bool IntersectRayPlaneZ(const glm::vec3& rayOrig, const glm::vec3& rayDir, float zPlane, glm::vec3& outPos) {
        if (std::abs(rayDir.z) <= 1e-6f) return false;
        const float t = (zPlane - rayOrig.z) / rayDir.z;
        if (t <= 0.0f) return false;
        outPos = rayOrig + rayDir * t;
        return true;
    }

    bool IntersectRaySphere(const glm::vec3& rayOrig,
                            const glm::vec3& rayDir,
                            const glm::vec3& center,
                            float radius,
                            glm::vec3& outPos,
                            glm::vec3& outNormal) {
        const glm::vec3 oc = rayOrig - center;
        const float b = glm::dot(oc, rayDir);
        const float c = glm::dot(oc, oc) - radius * radius;
        const float disc = b * b - c;
        if (disc < 0.0f) return false;
        const float t = -b - std::sqrt(disc);
        if (t <= 0.0f) return false;
        outPos = rayOrig + rayDir * t;
        outNormal = glm::normalize(outPos - center);
        return true;
    }

    struct CDAGAdmittedMesh {
        std::shared_ptr<RHIMesh> Mesh;
        ArenaGeometryHandle ArenaHandle{};
    };

    bool CreateCDAGSurfaceMesh(UnifiedGeometryArena* arena,
                               uint64_t assetKey,
                               const std::string& name,
                               int div,
                               float halfWidth,
                               float halfHeight,
                               float sphereRadius,
                               CDAGAdmittedMesh& outMesh) {
        std::vector<glm::vec3> positions;
        std::vector<glm::vec3> normals;
        std::vector<glm::vec2> uvs;
        std::vector<uint32_t> indices;
        const int stride = div + 1;
        positions.reserve(static_cast<size_t>(stride) * stride);
        normals.reserve(static_cast<size_t>(stride) * stride);
        uvs.reserve(static_cast<size_t>(stride) * stride);
        float maxZ = 0.01f;
        for (int y = 0; y <= div; ++y) {
            for (int x = 0; x <= div; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(div);
                const float fy = static_cast<float>(y) / static_cast<float>(div);
                const float px = (fx * 2.0f - 1.0f) * halfWidth;
                const float py = (fy * 2.0f - 1.0f) * halfHeight;
                float pz = 0.0f;
                glm::vec3 nrm{ 0.0f, 0.0f, 1.0f };
                if (sphereRadius > 0.0f) {
                    const float d2 = px * px + py * py;
                    pz = std::sqrt(std::max(0.0f, sphereRadius * sphereRadius - d2));
                    nrm = glm::normalize(glm::vec3(px, py, pz));
                    maxZ = std::max(maxZ, pz);
                }
                positions.emplace_back(px, py, pz);
                normals.push_back(nrm);
                uvs.emplace_back(fx, fy);
            }
        }
        for (int y = 0; y < div; ++y) {
            for (int x = 0; x < div; ++x) {
                const uint32_t i0 = static_cast<uint32_t>(y * stride + x);
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = i0 + static_cast<uint32_t>(stride);
                const uint32_t i3 = i2 + 1u;
                indices.insert(indices.end(), { i0, i1, i3, i0, i3, i2 });
            }
        }

        KiteMeshSource src{};
        src.Name = name;
        src.Vertices = positions;
        src.Normals = normals;
        src.UVs = uvs;
        src.Indices = indices;
        src.HalfExtent = { halfWidth, halfHeight, std::max(0.025f, maxZ) };
        src.BoundingSize = src.HalfExtent * 2.0f;

        StaticClusterDAGProfile dagProfile{};
        dagProfile.BaseMeshletProfile.MaxVertices = 64u;
        dagProfile.BaseMeshletProfile.MaxTriangles = 126u;
        dagProfile.TargetClustersPerGroup = 4u;
        dagProfile.SimplifyTargetRatio = 0.5f;
        const StaticClusterDAGBuildResult dagBuild = StaticClusterDAGBuilder::Build(src, dagProfile);
        if (!dagBuild.Success || dagBuild.Data.Nodes.empty()) return false;
        std::vector<uint8_t> gpuBlob;
        std::string blobErr;
        if (!StaticClusterDAGBuilder::PackGPUHierarchyBlob(dagBuild.Data, gpuBlob, &blobErr)) return false;

        outMesh.Mesh = RHIMesh::CreateFromRaw(positions, indices, normals, uvs, glm::vec4(1.0f), name);
        if (!outMesh.Mesh || !outMesh.Mesh->IsValid() || !arena || !arena->IsValid()) return false;

        AssetGeometryAdmissionRequest adm{};
        adm.AssetKey = assetKey;
        adm.AssetName = name;
        adm.FallbackMeshView = outMesh.Mesh->CaptureView();
        adm.OptionalHierarchyData = gpuBlob.data();
        adm.OptionalHierarchyBytes = gpuBlob.size();
        outMesh.ArenaHandle = arena->AdmitAssetGeneration(adm);
        return outMesh.ArenaHandle.Valid && outMesh.ArenaHandle.HasHierarchy;
    }

    MaterialGraphDocument MakeDecalGraphDoc(const std::string& name,
                                            uint64_t identity,
                                            const std::string& albedoRel,
                                            const std::string& normalRel,
                                            const std::string& roughRel,
                                            float metallic,
                                            bool clearcoatIneligible = false) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "None";
        doc.DepthWrite = true;
        if (!doc.Nodes.empty()) {
            if (const auto* def = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                def && !def->Signatures.empty()) {
                doc.Nodes[0].Inputs.clear();
                for (const auto& pin : def->Signatures.back().Inputs) {
                    MaterialGraphPin p{ pin.Name, *pin.Type, pin.Default, {} };
                    if (pin.Name == "Metallic") {
                        p.Default = MaterialValue{ MaterialValueType::Float, { metallic } };
                    } else if (clearcoatIneligible && pin.Name == "Clearcoat") {
                        p.Default = MaterialValue{ MaterialValueType::Float, { 0.85f } };
                    }
                    doc.Nodes[0].Inputs.push_back(std::move(p));
                }
            }
        }

        MaterialGraphNode uvNode{};
        uvNode.ID = 2u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
        doc.Nodes.push_back(std::move(uvNode));

        auto addTexNode = [&](uint32_t id, const std::string& path, const std::string& space) {
            MaterialGraphNode t{};
            t.ID = id;
            t.Type = "SampleTexture2D";
            t.Properties.push_back({ "texturePath", path, {} });
            t.Properties.push_back({ "colorSpace", space, {} });
            t.Properties.push_back({ "sampler", std::string("LinearClamp"), {} });
            t.Properties.push_back({ "fallback", std::string("White"), {} });
            MaterialGraphPin uvIn{};
            uvIn.Name = "uv";
            uvIn.Type = MaterialValueType::Float2;
            uvIn.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
            t.Inputs.push_back(std::move(uvIn));
            t.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
            t.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
            t.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
            doc.Nodes.push_back(std::move(t));
            doc.Connections.push_back({ { 2u, "uv" }, { id, "uv" }, {} });
        };

        addTexNode(3u, albedoRel, "sRGB");
        doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "BaseColor" }, {} });
        doc.Connections.push_back({ { 3u, "a" }, { 1u, "Opacity" }, {} });

        if (!normalRel.empty()) {
            addTexNode(4u, normalRel, "Linear");
            doc.Connections.push_back({ { 4u, "rgb" }, { 1u, "Normal" }, {} });
        }
        if (!roughRel.empty()) {
            addTexNode(5u, roughRel, "Linear");
            doc.Connections.push_back({ { 5u, "a" }, { 1u, "Roughness" }, {} });
        }
        return doc;
    }

    struct CpuDecalMaterialSpec {
        glm::vec4 BaseColor{ 1.0f };
        float Roughness = 0.5f;
        float Metallic = 0.0f;
        float NormalStrength = 1.0f;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        bool HasAlbedoTex = false;
        bool HasNormalTex = false;
        bool HasRoughTex = false;
        bool HasMetalTex = false;
        bool PackedORM = false;
        std::vector<glm::vec4> AlbedoTexLinear;
        std::vector<glm::vec4> NormalTexEncoded;
        std::vector<glm::vec4> RoughTexLinear;
        std::vector<glm::vec4> MetalTexLinear;
        uint32_t TexW = 1u;
        uint32_t TexH = 1u;
    };

    glm::vec4 SampleConstOrGrid(const std::vector<glm::vec4>& tex, uint32_t w, uint32_t h, const glm::vec2& uv) {
        if (tex.empty() || w == 0u || h == 0u) return glm::vec4(1.0f);
        if (w == 1u && h == 1u) return tex[0];
        const float u = std::clamp(uv.x, 0.0f, 1.0f) * static_cast<float>(w) - 0.5f;
        const float v = std::clamp(uv.y, 0.0f, 1.0f) * static_cast<float>(h) - 0.5f;
        const float x0f = std::floor(u);
        const float y0f = std::floor(v);
        const float fx = u - x0f;
        const float fy = v - y0f;
        const uint32_t x0 = static_cast<uint32_t>(std::clamp(static_cast<int>(x0f), 0, static_cast<int>(w) - 1));
        const uint32_t y0 = static_cast<uint32_t>(std::clamp(static_cast<int>(y0f), 0, static_cast<int>(h) - 1));
        const uint32_t x1 = std::min(w - 1u, x0 + 1u);
        const uint32_t y1 = std::min(h - 1u, y0 + 1u);
        const glm::vec4 c00 = tex[static_cast<size_t>(y0) * w + x0];
        const glm::vec4 c10 = tex[static_cast<size_t>(y0) * w + x1];
        const glm::vec4 c01 = tex[static_cast<size_t>(y1) * w + x0];
        const glm::vec4 c11 = tex[static_cast<size_t>(y1) * w + x1];
        const glm::vec4 c0 = c00 * (1.0f - fx) + c10 * fx;
        const glm::vec4 c1 = c01 * (1.0f - fx) + c11 * fx;
        return c0 * (1.0f - fy) + c1 * fy;
    }

    struct CpuDecalEvalEntry {
        RenderDecalVolume Decal{};
        CpuDecalMaterialSpec Mat{};
        uint32_t StableKey = 0u;
    };

    struct CpuDecalRefResult {
        glm::vec4 BaseColor{ 0.0f };
        glm::vec4 Normal{ 0.0f };
        glm::vec4 RoughMetalWeight{ 0.0f };
        uint32_t CorrespondenceHash = 0u;
    };

    CpuDecalRefResult EvaluateCpuDecalReference(const std::vector<CpuDecalEvalEntry>& orderedBottomToTop,
                                                  const glm::vec3& worldPos,
                                                  const glm::vec3& geomN,
                                                  uint32_t receiverMask,
                                                  const glm::vec3& camPos) {
        CpuDecalRefResult out{};
        if (receiverMask == 0u) return out;
        glm::vec3 accumColor{ 0.0f };
        float accumAlbedoA = 0.0f;
        glm::vec3 accumNormal{ 0.0f };
        float accumNormalA = 0.0f;
        float accumReplaceNum = 0.0f;
        float accumRough = 0.0f;
        float accumMetal = 0.0f;
        float accumRMA = 0.0f;
        uint32_t corr = 0u;

        for (const auto& item : orderedBottomToTop) {
            const auto& d = item.Decal;
            if ((receiverMask & d.LayerMask) == 0u) continue;
            const glm::vec3 localPos = glm::vec3(d.WorldToLocal * glm::vec4(worldPos, 1.0f));
            if (std::abs(localPos.x) > 0.5f || std::abs(localPos.y) > 0.5f || std::abs(localPos.z) > 0.5f) {
                continue;
            }
            const glm::mat4 w2lT = glm::transpose(d.WorldToLocal);
            const glm::vec3 row0 = glm::vec3(w2lT[0]);
            const glm::vec3 row1 = glm::vec3(w2lT[1]);
            const glm::vec3 row2 = glm::vec3(w2lT[2]);
            const glm::vec3 projAxisWS = SafeNormalizeCPU(-row2, geomN);
            const float cosTheta = std::abs(glm::dot(geomN, projAxisWS));
            const float angleLo = std::min(std::clamp(d.AngleFadeStart, 0.0f, 1.0f), std::clamp(d.AngleFadeEnd, 0.0f, 1.0f));
            const float angleHi = std::max(std::clamp(d.AngleFadeStart, 0.0f, 1.0f), std::clamp(d.AngleFadeEnd, 0.0f, 1.0f));
            const float angleFade = (angleHi - angleLo > 1e-5f)
                ? SmoothStepCPU(angleLo, angleHi, cosTheta)
                : ((angleHi > 1e-5f) ? (cosTheta >= angleHi ? 1.0f : 0.0f) : 1.0f);

            float distFade = 1.0f;
            if (d.FadeDistance > 0.0f) {
                const float camDist = glm::length(worldPos - camPos);
                if (d.FadeRange > 1e-5f) {
                    distFade = 1.0f - SmoothStepCPU(d.FadeDistance, d.FadeDistance + d.FadeRange, camDist);
                } else {
                    distFade = (camDist <= d.FadeDistance) ? 1.0f : 0.0f;
                }
            }
            const float masterFade = std::clamp(angleFade * distFade * std::clamp(d.Opacity * d.TintColor.a, 0.0f, 1.0f), 0.0f, 1.0f);
            if (masterFade <= 1e-5f) continue;

            const glm::vec2 uvScale = item.Mat.UVScale * d.UVScale;
            const glm::vec2 uvOffset = item.Mat.UVOffset + d.UVOffset;
            const glm::vec2 uv = (glm::vec2(localPos.x, localPos.y) + 0.5f) * uvScale + uvOffset;

            glm::vec4 matBase = item.Mat.BaseColor;
            if (item.Mat.HasAlbedoTex) {
                matBase *= SampleConstOrGrid(item.Mat.AlbedoTexLinear, item.Mat.TexW, item.Mat.TexH, uv);
            }
            const float alpha = std::clamp(matBase.a * masterFade, 0.0f, 1.0f);
            if (alpha <= 1e-4f || d.ChannelMask == DecalChannelMask::None) continue;

            const uint32_t ch = static_cast<uint32_t>(d.ChannelMask);
            if ((ch & 1u) != 0u) {
                const glm::vec3 decalColor = glm::max(glm::vec3(matBase) * glm::vec3(d.TintColor), glm::vec3(0.0f));
                accumColor = decalColor * alpha + accumColor * (1.0f - alpha);
                accumAlbedoA = alpha + accumAlbedoA * (1.0f - alpha);
            }
            if ((ch & 4u) != 0u) {
                float r = std::clamp(item.Mat.Roughness, 0.04f, 1.0f);
                float m = std::clamp(item.Mat.Metallic, 0.0f, 1.0f);
                if (item.Mat.HasRoughTex) {
                    const glm::vec4 rs = SampleConstOrGrid(item.Mat.RoughTexLinear, item.Mat.TexW, item.Mat.TexH, uv);
                    if (item.Mat.PackedORM) {
                        r = std::clamp(rs.g * r, 0.04f, 1.0f);
                        m = std::clamp(rs.b * m, 0.0f, 1.0f);
                    } else {
                        r = std::clamp(rs.r * r, 0.04f, 1.0f);
                    }
                }
                if (item.Mat.HasMetalTex && !item.Mat.PackedORM) {
                    const glm::vec4 ms = SampleConstOrGrid(item.Mat.MetalTexLinear, item.Mat.TexW, item.Mat.TexH, uv);
                    m = std::clamp(ms.r * m, 0.0f, 1.0f);
                }
                accumRough = r * alpha + accumRough * (1.0f - alpha);
                accumMetal = m * alpha + accumMetal * (1.0f - alpha);
                accumRMA = alpha + accumRMA * (1.0f - alpha);
            }
            const float effNormalStrength = item.Mat.NormalStrength * std::max(d.NormalStrength, 0.0f);
            if ((ch & 2u) != 0u && item.Mat.HasNormalTex && effNormalStrength > 1e-4f) {
                const glm::vec3 decT = SafeNormalizeCPU(row0, { 1.0f, 0.0f, 0.0f });
                const glm::vec3 decB = SafeNormalizeCPU(row1, { 0.0f, 1.0f, 0.0f });
                glm::vec3 T = decT - geomN * glm::dot(decT, geomN);
                if (glm::dot(T, T) > 1e-6f) {
                    T = glm::normalize(T);
                } else {
                    const glm::vec3 altB = decB - geomN * glm::dot(decB, geomN);
                    if (glm::dot(altB, altB) > 1e-6f) {
                        T = glm::normalize(glm::cross(altB, geomN));
                    } else {
                        const glm::vec3 up = (std::abs(geomN.y) < 0.999f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                        T = glm::normalize(glm::cross(up, geomN));
                    }
                }
                glm::vec3 B = SafeNormalizeCPU(glm::cross(geomN, T), decB);
                if (glm::dot(B, decB) < 0.0f) B = -B;
                const glm::vec4 nSample = SampleConstOrGrid(item.Mat.NormalTexEncoded, item.Mat.TexW, item.Mat.TexH, uv);
                glm::vec3 tsN = glm::vec3(nSample) * 2.0f - 1.0f;
                tsN.x *= effNormalStrength;
                tsN.y *= effNormalStrength;
                tsN = SafeNormalizeCPU(tsN, { 0.0f, 0.0f, 1.0f });
                const glm::vec3 decNrmWS = SafeNormalizeCPU(T * tsN.x + B * tsN.y + geomN * tsN.z, geomN);
                accumNormal = decNrmWS * alpha + accumNormal * (1.0f - alpha);
                accumNormalA = alpha + accumNormalA * (1.0f - alpha);
                const float isLin = (d.NormalBlendMode == DecalNormalBlendMode::LinearBlend) ? 1.0f : 0.0f;
                accumReplaceNum = isLin * alpha + accumReplaceNum * (1.0f - alpha);
            }

            const uint32_t qx = static_cast<uint32_t>(std::clamp(std::floor((localPos.x + 0.5f) * 64.0f), 0.0f, 64.0f));
            const uint32_t qy = static_cast<uint32_t>(std::clamp(std::floor((localPos.y + 0.5f) * 64.0f), 0.0f, 64.0f));
            const uint32_t seed = HashDecalCorrespondenceSeedCPU(d, item.StableKey);
            const uint32_t matGen = 1u;
            uint32_t w2lHash = HashQuantizedVec4CPU(w2lT[0]);
            w2lHash = HashDecalUintCPU(w2lHash ^ HashQuantizedVec4CPU(w2lT[1]));
            w2lHash = HashDecalUintCPU(w2lHash ^ HashQuantizedVec4CPU(w2lT[2]));
            w2lHash = HashDecalUintCPU(w2lHash ^ HashQuantizedVec4CPU(w2lT[3]));
            const uint32_t packedFlags = PackDecalGPUFlags(d.ChannelMask, d.NormalBlendMode, d.SortOrder);
            const uint32_t layerSeed = HashDecalUintCPU(
                seed ^
                (matGen * 0x9E3779B9u) ^
                w2lHash ^
                packedFlags ^
                ((qx + 1u) * 73856093u) ^
                ((qy + 1u) * 19349663u));
            corr = HashDecalUintCPU(corr ^ layerSeed);
            if (corr == 0u) corr = 1u;
        }

        out.BaseColor = glm::vec4(accumColor, std::clamp(accumAlbedoA, 0.0f, 1.0f));
        if (accumNormalA > 1e-4f && glm::dot(accumNormal, accumNormal) > 1e-8f) {
            out.Normal = glm::vec4(glm::normalize(accumNormal), std::clamp(accumNormalA, 0.0f, 1.0f));
        }
        const float replaceWeight = (accumNormalA > 1e-4f) ? std::clamp(accumReplaceNum / accumNormalA, 0.0f, 1.0f) : 0.0f;
        out.RoughMetalWeight = glm::vec4(
            std::clamp(accumRough, 0.0f, 1.0f),
            std::clamp(accumMetal, 0.0f, 1.0f),
            replaceWeight,
            std::clamp(accumRMA, 0.0f, 1.0f));
        out.CorrespondenceHash = corr;
        return out;
    }

    bool RunSubtestA_ZeroDecalBypassParity(RHIDevice& device, RHISceneRenderer& renderer) {
        auto cube = RHIMesh::CreateCube(1.0f);
        M24_DBUF_CHECK(cube && cube->IsValid(), "SubA cube creation failed");

        RHIMaterialDesc md{};
        md.ShadingModel = RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.8f, 0.4f, 0.25f, 1.0f };
        md.Roughness = 0.45f;
        auto mat = std::make_shared<RHIMaterial>(md);

        RenderWorld world{};
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.3f, 0.6f, 0.8f));
        world.DirectionalLight->Intensity = 1.8f;
        world.DirectionalLight->AmbientIntensity = 0.25f;
        world.DirectionalLight->CastsShadows = false;

        RenderMeshInstance inst{};
        inst.EntityID = 101u;
        inst.StableUUID = 101u;
        inst.NativeMesh = cube;
        inst.NativeView = cube->CaptureView();
        inst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.5f });
        inst.Material.RHIMaterialAsset = mat;
        inst.Material.AlbedoColor = md.BaseColor;
        inst.CastsShadows = false;
        world.Meshes.push_back(inst);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubA_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubA_Depth")),
                       "SubA target init failed");

        PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableDecals = false;
        settings.EnableGTAO = true;
        settings.EnableSSR = true;
        settings.EnableToneMapping = false;
        settings.EnableSkybox = false;
        settings.EnableShadows = false;
        settings.EnableParticles = false;
        settings.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, settings, W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubA ViewTargets failed");

        // 1. Reference with EnableDecals = false
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA ref render failed");
        const auto refImg = ReadbackRGBA8(colorTex);

        // 2. EnableDecals = true with zero decals -> must bypass Stage 1 cleanly with parity
        settings.EnableDecals = true;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA zero-decal bypass render failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle,
                       "SubA expected BypassedIdle when world has zero decals");
        M24_DBUF_CHECK(renderer.GetLastStage1ReceiverNormalTexture() == nullptr &&
                       renderer.GetLastStage1ReceiverLayerMaskTexture() == nullptr,
                       "SubA expected zero Stage 1 targets allocated on zero-decal bypass");
        const auto zeroDecalImg = ReadbackRGBA8(colorTex);
        const float diffZero = MeanRGBDiff(zeroDecalImg, refImg);
        M24_DBUF_CHECK(diffZero < 1e-4f, "SubA zero-decal bypass color parity mismatch: diff=" + std::to_string(diffZero));

        // 3. Out-of-frustum / beyond-fade decal must also cull to 0 active decals and bypass Stage 1
        world.Decals.push_back(MakeWorldDecal(501u, { 0.0f, 0.0f, 50.0f }, { 1.0f, 1.0f, 1.0f }));
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA culled-decal render failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle &&
                       renderer.GetLastStage1ReceiverNormalTexture() == nullptr,
                       "SubA expected frustum-culled decal to trigger zero-decal bypass");

        std::cout << "  PASS SubtestA Zero-Decal Bypass Parity (diff=" << diffZero << ")\n";
        return true;
    }

    bool RunSubtestB_ForwardRoutesNormalMasksAndGTAO(RHIType backend,
                                                      RHIDevice& device,
                                                      RHISceneRenderer& renderer,
                                                      const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string tgaRel = "m24_decal_buffer_temp/m24_cutout_split_" + tag + ".tga";
        const std::string mgCutoutRel = "m24_decal_buffer_temp/m24_cutout_graph_" + tag + ".kiteasset";
        const std::string mgBindlessRel = "m24_decal_buffer_temp/m24_bindless_graph_" + tag + ".kiteasset";
        const auto tgaPath = tempDir / ("m24_cutout_split_" + tag + ".tga");
        M24_DBUF_CHECK(WriteSplitAlphaTGA(tgaPath), "SubB write split alpha TGA failed");
        const auto mgCutoutPath = tempDir / ("m24_cutout_graph_" + tag + ".kiteasset");
        const auto mgBindlessPath = tempDir / ("m24_bindless_graph_" + tag + ".kiteasset");
        MaterialGraphDiagnostic mgDiag{};
        M24_DBUF_CHECK(MaterialGraph::Save(mgCutoutPath, MakeCutoutTexturedGraphDoc("M24Cutout_" + tag, 924011ull, tgaRel), &mgDiag),
                       "SubB save cutout graph: " + mgDiag.Code + ": " + mgDiag.Message);
        M24_DBUF_CHECK(MaterialGraph::Save(mgBindlessPath, MakeBindlessOpaqueGraphDoc("M24Bindless_" + tag, 924012ull), &mgDiag),
                       "SubB save bindless graph: " + mgDiag.Code + ": " + mgDiag.Message);

        auto cube = RHIMesh::CreateCube(0.45f);
        auto backWall = RHIMesh::CreateCube(0.95f);
        auto skel = MakeSkinnedCube(0.45f);
        M24_DBUF_CHECK(cube && cube->IsValid() && backWall && backWall->IsValid() && skel && skel->IsValid(),
                       "SubB meshes invalid");
        auto cubeView = cube->CaptureView();
        auto backView = backWall->CaptureView();

        // Admit cube into UnifiedGeometryArena so GPUIndirectLOD can drive static builtin cubes via VSMainIndirectArena
        auto* arena = renderer.GetGeometryArena();
        M24_DBUF_CHECK(arena && arena->IsValid(), "SubB geometry arena invalid");
        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = 924020ull;
        admReq.AssetName = "M24_SubB_Cube";
        admReq.FallbackMeshView = cubeView;
        const auto admHandle = arena->AdmitAssetGeneration(admReq);
        M24_DBUF_CHECK(admHandle.Valid, "SubB arena admit failed");

        // Create tilted tangent-space normal map so m_OpaqueSceneNormal diverges sharply from smooth Stage 1 geometric normal
        RHITexture tiltedNrmTex;
        {
            auto desc = RHITextureDesc::RenderTarget2D(4u, 4u, RHITextureFormat::RGBA8_UNORM, "SubB_TiltedNormal");
            desc.Usage = RHITextureUsage::ShaderResource;
            M24_DBUF_CHECK(tiltedNrmTex.Init(desc), "SubB tilted normal tex init failed");
            std::vector<uint8_t> bytes(4u * 4u * 4u);
            // Tangent normal ~ normalize(0.7, 0.0, 0.7) -> encoded (~217, 128, 217, 255)
            for (size_t i = 0u; i < 16u; ++i) {
                bytes[i * 4u + 0u] = 225u;
                bytes[i * 4u + 1u] = 128u;
                bytes[i * 4u + 2u] = 215u;
                bytes[i * 4u + 3u] = 255u;
            }
            nri::TextureSubresourceUploadDesc sub{ bytes.data(), 1u, 4u * 4u, 16u * 4u };
            nri::TextureUploadDesc up{};
            up.texture = tiltedNrmTex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
            M24_DBUF_CHECK(device.UploadData(&up, 1, nullptr, 0) == nri::Result::SUCCESS, "SubB normal map upload failed");
        }
        auto normalTexPtr = std::shared_ptr<RHITexture>(&tiltedNrmTex, [](RHITexture*) {});

        RHIMaterialDesc mdNormalMapped{};
        mdNormalMapped.ShadingModel = RHIShadingModel::TexturedPBR;
        mdNormalMapped.SurfaceType = SurfaceType::Opaque;
        mdNormalMapped.BaseColor = { 0.8f, 0.8f, 0.8f, 1.0f };
        mdNormalMapped.Roughness = 0.4f;
        auto matNormalMapped = std::make_shared<RHIMaterial>(mdNormalMapped);
        matNormalMapped->SetTexture(RHITextureSlot::Normal, normalTexPtr);

        RHIMaterialDesc mdSolid{};
        mdSolid.ShadingModel = RHIShadingModel::SolidColor;
        mdSolid.SurfaceType = SurfaceType::Opaque;
        mdSolid.BaseColor = { 0.75f, 0.75f, 0.78f, 1.0f };
        mdSolid.Roughness = 0.6f;
        auto matSolid = std::make_shared<RHIMaterial>(mdSolid);

        RHIMaterialDesc mdOptOut = mdSolid;
        mdOptOut.BaseColor = { 0.3f, 0.5f, 0.8f, 1.0f };
        auto matOptOut = std::make_shared<RHIMaterial>(mdOptOut);

        RenderWorld world{};
        world.SceneRevision = 2u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.25f, 0.55f, 0.85f));
        world.DirectionalLight->Intensity = 1.9f;
        world.DirectionalLight->AmbientIntensity = 0.35f;
        world.DirectionalLight->CastsShadows = false;

        // Column 1 (-2.2, 0.0, -4.0): Static NormalMapped cube with mask = 0x000000A5u
        RenderMeshInstance nrmInst{};
        nrmInst.EntityID = 201u;
        nrmInst.StableUUID = 201u;
        nrmInst.NativeMesh = cube;
        nrmInst.NativeView = cubeView;
        nrmInst.WorldTransform = glm::translate(glm::mat4(1.0f), { -2.1f, 0.0f, -4.2f });
        nrmInst.Material.RHIMaterialAsset = matNormalMapped;
        nrmInst.Material.AlbedoColor = mdNormalMapped.BaseColor;
        nrmInst.DecalReceiverMask = 0x000000A5u;
        nrmInst.CastsShadows = false;
        world.Meshes.push_back(nrmInst);

        // Column 2 (-1.05, 0.0, -4.2): Opt-out static cube with mask = 0u
        RenderMeshInstance optInst{};
        optInst.EntityID = 202u;
        optInst.StableUUID = 202u;
        optInst.NativeMesh = cube;
        optInst.NativeView = cubeView;
        optInst.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.05f, 0.0f, -4.2f });
        optInst.Material.RHIMaterialAsset = matOptOut;
        optInst.Material.AlbedoColor = mdOptOut.BaseColor;
        optInst.DecalReceiverMask = 0u;
        optInst.CastsShadows = false;
        world.Meshes.push_back(optInst);

        // Column 3 (0.0, 0.0, -4.2 front + -5.6 back): Cutout MaterialGraph (mask = 0x0000000Fu) over background wall (0xF0000000u)
        RenderMeshInstance cutoutInst{};
        cutoutInst.EntityID = 203u;
        cutoutInst.StableUUID = 203u;
        cutoutInst.NativeMesh = cube;
        cutoutInst.NativeView = cubeView;
        cutoutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.2f });
        cutoutInst.Material.UseMaterialGraph = true;
        cutoutInst.Material.MaterialPath = mgCutoutRel;
        cutoutInst.DecalReceiverMask = 0x0000000Fu;
        cutoutInst.CastsShadows = false;
        world.Meshes.push_back(cutoutInst);

        RenderMeshInstance cutoutBackInst{};
        cutoutBackInst.EntityID = 204u;
        cutoutBackInst.StableUUID = 204u;
        cutoutBackInst.NativeMesh = backWall;
        cutoutBackInst.NativeView = backView;
        cutoutBackInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -6.2f });
        cutoutBackInst.Material.RHIMaterialAsset = matSolid;
        cutoutBackInst.Material.AlbedoColor = mdSolid.BaseColor;
        cutoutBackInst.DecalReceiverMask = 0xF0000000u;
        cutoutBackInst.CastsShadows = false;
        world.Meshes.push_back(cutoutBackInst);

        // Column 4 (1.1, 0.0, -4.2): Bindless MaterialGraph (mask = 0x12345678u)
        RenderMeshInstance bindlessInst{};
        bindlessInst.EntityID = 205u;
        bindlessInst.StableUUID = 205u;
        bindlessInst.NativeMesh = cube;
        bindlessInst.NativeView = cubeView;
        bindlessInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.1f, 0.0f, -4.2f });
        bindlessInst.Material.UseMaterialGraph = true;
        bindlessInst.Material.MaterialPath = mgBindlessRel;
        bindlessInst.DecalReceiverMask = 0x12345678u;
        bindlessInst.CastsShadows = false;
        world.Meshes.push_back(bindlessInst);

        // Column 5 (2.15, 0.0, -4.2): Skeletal space6 cube (mask = 0x0000005Au)
        RenderSkinInstance skinInst{};
        skinInst.EntityID = 206u;
        skinInst.StableUUID = 206u;
        skinInst.NativeMesh = skel;
        skinInst.NativeView = skel->CaptureView();
        skinInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 2.15f, 0.0f, -4.2f });
        skinInst.WorldBoundsMin = glm::vec3(2.15f, 0.0f, -4.2f) - glm::vec3(0.5f);
        skinInst.WorldBoundsMax = glm::vec3(2.15f, 0.0f, -4.2f) + glm::vec3(0.5f);
        skinInst.HasValidBounds = true;
        skinInst.DecalReceiverMask = 0x0000005Au;
        skinInst.CastsShadows = false;
        RenderPackedBoneMatrix3x4 idMat{};
        skinInst.CurrPalette = { idMat };
        skinInst.PrevPalette = { idMat };
        RenderMaterialData skinMat{};
        skinMat.RHIMaterialAsset = matSolid;
        skinMat.AlbedoColor = mdSolid.BaseColor;
        skinInst.SubmeshMaterials = { skinMat };
        world.Skins.push_back(skinInst);

        // One active in-frustum decal covering scene -> triggers NativeDBuffer Stage 1 pipeline
        world.Decals.push_back(MakeWorldDecal(601u, { 0.0f, 0.0f, -4.5f }, { 8.0f, 4.0f, 6.0f }));

        constexpr uint32_t W = 320u;
        constexpr uint32_t H = 160u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubB_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubB_Depth")),
                       "SubB target init failed");

        PerspectiveCamera cam(56.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeSettings = [&](GeometryVisibilityMode geomMode, bool decalsEnabled) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = geomMode;
            s.EnableBindlessMaterials = true;
            s.EnableDecals = decalsEnabled;
            s.EnableGTAO = true;
            s.EnableSSR = true;
            s.EnableToneMapping = false;
            s.EnableSkybox = false;
            s.EnableShadows = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            s.ClearColor = { 0.05f, 0.05f, 0.05f, 1.0f };
            return s;
        };

        auto vt = BuildTargetsForSettings(device, makeSettings(GeometryVisibilityMode::CPUForward, true),
                                          W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubB ViewTargets failed");

        // Reference without decals
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, false), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB CPUForward ref failed");
        const auto refImg = ReadbackRGBA8(colorTex);

        // Active Stage 1 across CPUForward (includes NormalMap cube, OptOut, Cutout graph, Bindless graph, Skinned)
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB CPUForward Stage 1 failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                       "SubB expected NativeDBuffer route");
        const auto cpuStage1Img = ReadbackRGBA8(colorTex);
        const float diffCpu = MeanRGBDiff(cpuStage1Img, refImg);
        M24_DBUF_CHECK(diffCpu < 0.025f, "SubB Stage 1 + GTAO vs ref parity too noisy: diff=" + std::to_string(diffCpu));

        const auto* stage1NrmTex = renderer.GetLastStage1ReceiverNormalTexture();
        const auto* stage1MaskTex = renderer.GetLastStage1ReceiverLayerMaskTexture();
        const auto* postNrmTex = renderer.GetLastOpaqueSceneNormalTexture();
        M24_DBUF_CHECK(stage1NrmTex && stage1NrmTex->IsValid() && stage1MaskTex && stage1MaskTex->IsValid() &&
                       postNrmTex && postNrmTex->IsValid(),
                       "SubB missing Stage 1 or OpaqueSceneNormal output");

        const auto stage1Nrm = ReadbackRGBA16F(*stage1NrmTex, RHIResourceLayout::ShaderResource);
        const auto stage1Masks = ReadbackR32UInt(*stage1MaskTex, RHIResourceLayout::ShaderResource);
        const auto postNrm = ReadbackRGBA16F(*postNrmTex, RHIResourceLayout::ShaderResource);

        auto idxAt = [&](const glm::vec3& wp) -> size_t {
            uint32_t px = 0u, py = 0u;
            ProjectWorldPoint(cam, W, H, wp, px, py);
            return static_cast<size_t>(py) * W + px;
        };

        const size_t nrmIdx = idxAt({ -2.1f, 0.0f, -3.975f });
        const size_t optIdx = idxAt({ -1.05f, 0.0f, -3.975f });
        const size_t cutTopIdx = idxAt({ 0.0f, 0.12f, -3.975f });
        const size_t cutHoleIdx = idxAt({ 0.0f, -0.12f, -3.975f });
        const size_t blIdx = idxAt({ 1.1f, 0.0f, -3.975f });
        const size_t skelIdx = idxAt({ 2.15f, 0.0f, -3.75f });
        const size_t skyIdx = static_cast<size_t>(4u) * W + 4u;

        M24_DBUF_CHECK(stage1Masks[nrmIdx] == 0x000000A5u,
                       "SubB static mask mismatch, got " + std::to_string(stage1Masks[nrmIdx]));
        M24_DBUF_CHECK(stage1Masks[optIdx] == 0u,
                       "SubB opt-out 0u mask mismatch, got " + std::to_string(stage1Masks[optIdx]));
        M24_DBUF_CHECK(stage1Masks[cutTopIdx] == 0x0000000Fu,
                       "SubB cutout opaque half mask mismatch, got " + std::to_string(stage1Masks[cutTopIdx]));
        M24_DBUF_CHECK(stage1Masks[cutHoleIdx] == 0xF0000000u,
                       "SubB cutout discarded half should expose background wall mask 0xF0000000, got " +
                       std::to_string(stage1Masks[cutHoleIdx]) +
                       " (cutTopMask=" + std::to_string(stage1Masks[cutTopIdx]) +
                       ", refHoleRGB=(" + std::to_string(refImg[cutHoleIdx].r) + "," + std::to_string(refImg[cutHoleIdx].g) + "," + std::to_string(refImg[cutHoleIdx].b) + ")" +
                       ", refTopRGB=(" + std::to_string(refImg[cutTopIdx].r) + "," + std::to_string(refImg[cutTopIdx].g) + "," + std::to_string(refImg[cutTopIdx].b) + ")" +
                       ", s1HoleRGB=(" + std::to_string(cpuStage1Img[cutHoleIdx].r) + "," + std::to_string(cpuStage1Img[cutHoleIdx].g) + "," + std::to_string(cpuStage1Img[cutHoleIdx].b) + "))");
        M24_DBUF_CHECK(stage1Masks[blIdx] == 0x12345678u,
                       "SubB Bindless MaterialGraph mask mismatch, got " + std::to_string(stage1Masks[blIdx]));
        M24_DBUF_CHECK(stage1Masks[skelIdx] == 0x0000005Au,
                       "SubB Skeletal space6 mask mismatch, got " + std::to_string(stage1Masks[skelIdx]));
        M24_DBUF_CHECK(stage1Masks[skyIdx] == 0u && stage1Nrm[skyIdx].w < 0.5f, "SubB sky pixel must stay cleared to 0");

        // Unperturbed geometric normal (+Z) in Stage 1 vs normal-mapped (+X+Z) in m_OpaqueSceneNormal
        M24_DBUF_CHECK(stage1Nrm[nrmIdx].z > 0.95f && std::abs(stage1Nrm[nrmIdx].x) < 0.1f,
                       "SubB Stage 1 normal must be unperturbed geometric +Z");
        M24_DBUF_CHECK(std::abs(postNrm[nrmIdx].x) > 0.25f && postNrm[nrmIdx].w > 0.5f,
                       "SubB post-opaque m_OpaqueSceneNormal must reflect perturbed normal map after Stage 1");

        // Switch to GPUIndirectLOD and verify indirect VSMainIndirectArena carries per-instance DecalReceiverMask
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::GPUIndirectLOD, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB GPUIndirectLOD Stage 1 failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD &&
                       renderer.GetLastCameraGPUIndirectCandidateCount() >= 2u,
                       "SubB expected active GPUIndirectLOD route");
        const auto indImg = ReadbackRGBA8(colorTex);
        const float diffInd = MeanRGBDiff(indImg, refImg);
        M24_DBUF_CHECK(diffInd < 0.025f, "SubB GPUIndirectLOD vs ref diff too high: " + std::to_string(diffInd));

        const auto indMasks = ReadbackR32UInt(*renderer.GetLastStage1ReceiverLayerMaskTexture(), RHIResourceLayout::ShaderResource);
        M24_DBUF_CHECK(indMasks[nrmIdx] == 0x000000A5u && indMasks[optIdx] == 0u &&
                       indMasks[cutTopIdx] == 0x0000000Fu && indMasks[blIdx] == 0x12345678u &&
                       indMasks[skelIdx] == 0x0000005Au,
                       "SubB GPUIndirectLOD Stage 1 ReceiverLayerMask verification failed");

        // Transient Graph aliasing / RenderTransientIntermediates=true verification
        auto vtTransient = BuildTargetsForSettings(device, makeSettings(GeometryVisibilityMode::CPUForward, true),
                                                   W, H, RHITextureFormat::RGBA8_UNORM, true);
        M24_DBUF_CHECK(vtTransient != nullptr, "SubB transient ViewTargets failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, true), nullptr, vtTransient);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB transient TGraph Stage 1 failed");

        std::cout << "  PASS SubtestB Forward Routes + Masks + Unperturbed Normal + Post-Stage1 GTAO (diffCpu="
                  << diffCpu << ", diffInd=" << diffInd << ")\n";
        return true;
    }

    bool RunSubtestC_HybridVisibilityStage1Extract(RHIType backend,
                                                  RHIDevice& device,
                                                  RHISceneRenderer& renderer,
                                                  const std::filesystem::path& /*tempDir*/) {
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string mgCutoutRel = "m24_decal_buffer_temp/m24_cutout_graph_" + tag + ".kiteasset";

        // Build tessellated quad grid with CDAG so VisibilityIndexed routes it through VisBuffer
        RHIRawMeshLODInput grid{};
        constexpr int kDiv = 8;
        for (int y = 0; y <= kDiv; ++y) {
            for (int x = 0; x <= kDiv; ++x) {
                const float fx = static_cast<float>(x) / kDiv;
                const float fy = static_cast<float>(y) / kDiv;
                grid.Positions.emplace_back(fx * 2.0f - 1.0f, fy * 2.0f - 1.0f, 0.0f);
                grid.Normals.emplace_back(0.0f, 0.0f, 1.0f);
                grid.UVs.emplace_back(fx, fy);
            }
        }
        for (int y = 0; y < kDiv; ++y) {
            for (int x = 0; x < kDiv; ++x) {
                const uint32_t i0 = static_cast<uint32_t>(y * (kDiv + 1) + x);
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = i0 + static_cast<uint32_t>(kDiv + 1);
                const uint32_t i3 = i2 + 1u;
                grid.Indices.insert(grid.Indices.end(), { i0, i1, i3, i0, i3, i2 });
            }
        }
        KiteMeshSource meshSrc{};
        meshSrc.Name = "M24_VisExtractGrid";
        meshSrc.Vertices = grid.Positions;
        meshSrc.Normals = grid.Normals;
        meshSrc.UVs = grid.UVs;
        meshSrc.Indices = grid.Indices;
        meshSrc.BoundingSize = glm::vec3(2.0f, 2.0f, 0.05f);
        meshSrc.HalfExtent = glm::vec3(1.0f, 1.0f, 0.025f);

        StaticClusterDAGProfile dagProfile{};
        dagProfile.BaseMeshletProfile.MaxVertices = 64u;
        dagProfile.BaseMeshletProfile.MaxTriangles = 126u;
        dagProfile.TargetClustersPerGroup = 4u;
        dagProfile.SimplifyTargetRatio = 0.5f;
        const StaticClusterDAGBuildResult dagBuild = StaticClusterDAGBuilder::Build(meshSrc, dagProfile);
        M24_DBUF_CHECK(dagBuild.Success && !dagBuild.Data.Nodes.empty(), "SubC CDAG build failed");
        std::vector<uint8_t> gpuBlob;
        std::string blobErr;
        M24_DBUF_CHECK(StaticClusterDAGBuilder::PackGPUHierarchyBlob(dagBuild.Data, gpuBlob, &blobErr), "SubC CDAG pack failed");

        auto dagMesh = RHIMesh::CreateFromRaw(
            grid.Positions, grid.Indices, grid.Normals, grid.UVs, glm::vec4(1.0f), "M24_VisExtractGrid");
        auto skel = MakeSkinnedCube(0.45f);
        auto cube = RHIMesh::CreateCube(0.45f);
        M24_DBUF_CHECK(dagMesh && dagMesh->IsValid() && skel && skel->IsValid() && cube && cube->IsValid(),
                       "SubC meshes invalid");
        auto dagView = dagMesh->CaptureView();

        auto* arena = renderer.GetGeometryArena();
        M24_DBUF_CHECK(arena && arena->IsValid(), "SubC geometry arena invalid");
        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = 924055ull;
        admReq.AssetName = "M24_SubC_DAGQuad";
        admReq.FallbackMeshView = dagView;
        admReq.OptionalHierarchyData = gpuBlob.data();
        admReq.OptionalHierarchyBytes = gpuBlob.size();
        const auto admHandle = arena->AdmitAssetGeneration(admReq);
        M24_DBUF_CHECK(admHandle.Valid && admHandle.HasHierarchy, "SubC CDAG admission failed");

        RHIMaterialDesc md{};
        md.ShadingModel = RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.85f, 0.55f, 0.25f, 1.0f };
        md.Roughness = 0.4f;
        auto mat = std::make_shared<RHIMaterial>(md);

        RenderWorld world{};
        world.SceneRevision = 3u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.4f, 0.9f));
        world.DirectionalLight->Intensity = 1.6f;
        world.DirectionalLight->AmbientIntensity = 0.3f;
        world.DirectionalLight->CastsShadows = false;

        RenderMeshInstance visA{};
        visA.EntityID = 301u;
        visA.StableUUID = 301u;
        visA.NativeMesh = dagMesh;
        visA.NativeView = dagView;
        visA.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -1.4f, 0.0f, -4.0f }), { 0.55f, 0.55f, 1.0f });
        visA.Material.RHIMaterialAsset = mat;
        visA.Material.AlbedoColor = md.BaseColor;
        visA.DecalReceiverMask = 0xAAAAAAAAu;
        visA.CastsShadows = false;
        world.Meshes.push_back(visA);

        RenderMeshInstance visB{};
        visB.EntityID = 302u;
        visB.StableUUID = 302u;
        visB.NativeMesh = dagMesh;
        visB.NativeView = dagView;
        visB.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.35f, 0.0f, -4.0f }), { 0.55f, 0.55f, 1.0f });
        visB.Material.RHIMaterialAsset = mat;
        visB.Material.AlbedoColor = md.BaseColor;
        visB.DecalReceiverMask = 0u;
        visB.CastsShadows = false;
        world.Meshes.push_back(visB);

        // Arbitrated Cutout MaterialGraph over VisBuffer grid
        RenderMeshInstance cutInst{};
        cutInst.EntityID = 303u;
        cutInst.StableUUID = 303u;
        cutInst.NativeMesh = cube;
        cutInst.NativeView = cube->CaptureView();
        cutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.7f, 0.0f, -4.2f });
        cutInst.Material.UseMaterialGraph = true;
        cutInst.Material.MaterialPath = mgCutoutRel;
        cutInst.DecalReceiverMask = 0x0F0F0F0Fu;
        cutInst.CastsShadows = false;
        world.Meshes.push_back(cutInst);

        // Arbitrated Skeletal space6 cube
        RenderSkinInstance skinInst{};
        skinInst.EntityID = 304u;
        skinInst.StableUUID = 304u;
        skinInst.NativeMesh = skel;
        skinInst.NativeView = skel->CaptureView();
        skinInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.75f, 0.0f, -4.2f });
        skinInst.WorldBoundsMin = glm::vec3(1.75f, 0.0f, -4.2f) - glm::vec3(0.5f);
        skinInst.WorldBoundsMax = glm::vec3(1.75f, 0.0f, -4.2f) + glm::vec3(0.5f);
        skinInst.HasValidBounds = true;
        skinInst.DecalReceiverMask = 0x55555555u;
        skinInst.CastsShadows = false;
        RenderPackedBoneMatrix3x4 idMat{};
        skinInst.CurrPalette = { idMat };
        skinInst.PrevPalette = { idMat };
        RenderMaterialData sm{};
        sm.RHIMaterialAsset = mat;
        sm.AlbedoColor = md.BaseColor;
        skinInst.SubmeshMaterials = { sm };
        world.Skins.push_back(skinInst);

        world.Decals.push_back(MakeWorldDecal(602u, { 0.0f, 0.0f, -4.0f }, { 8.0f, 4.0f, 6.0f }));

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubC_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubC_Depth")),
                       "SubC target init failed");

        PerspectiveCamera cam(56.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeVisSet = [&](bool decalsOn) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            s.EnableBindlessMaterials = true;
            s.EnableDecals = decalsOn;
            s.EnableGTAO = true;
            s.EnableSSR = true;
            s.EnableToneMapping = false;
            s.EnableSkybox = false;
            s.EnableShadows = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            return s;
        };

        auto vt = BuildTargetsForSettings(device, makeVisSet(true), W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubC ViewTargets failed");

        // Warm-up + reference with decals off
        for (int i = 0; i < 2; ++i) {
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeVisSet(false), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC ref render failed");
        }
        const auto refImg = ReadbackRGBA8(colorTex);

        // Two frames with decals on (Stage 1 extract + PreOpaque arbitration)
        for (int i = 0; i < 2; ++i) {
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeVisSet(true), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC Stage 1 vis render failed");
        }
        const auto route = renderer.GetLastEffectiveViewRoute();
        M24_DBUF_CHECK(route.VisibilityBufferActive && route.DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                       "SubC expected both VisibilityBufferActive and NativeDBuffer active");

        const auto visImg = ReadbackRGBA8(colorTex);
        const float diffVis = MeanRGBDiff(visImg, refImg);
        M24_DBUF_CHECK(diffVis < 0.025f, "SubC Visibility + Stage 1 color diff too high: " + std::to_string(diffVis));

        const auto stage1Nrm = ReadbackRGBA16F(*renderer.GetLastStage1ReceiverNormalTexture(), RHIResourceLayout::ShaderResource);
        const auto stage1Masks = ReadbackR32UInt(*renderer.GetLastStage1ReceiverLayerMaskTexture(), RHIResourceLayout::ShaderResource);
        const auto postNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

        auto idxAt = [&](const glm::vec3& wp) -> size_t {
            uint32_t px = 0u, py = 0u;
            ProjectWorldPoint(cam, W, H, wp, px, py);
            return static_cast<size_t>(py) * W + px;
        };
        const size_t visAIdx = idxAt({ -1.4f, 0.0f, -4.0f });
        const size_t visBIdx = idxAt({ -0.35f, 0.0f, -4.0f });
        const size_t cutIdx = idxAt({ 0.7f, 0.12f, -3.975f });
        const size_t skelIdx = idxAt({ 1.75f, 0.0f, -3.75f });
        const size_t skyIdx = static_cast<size_t>(4u) * W + 4u;

        M24_DBUF_CHECK(stage1Masks[visAIdx] == 0xAAAAAAAAu && stage1Nrm[visAIdx].z > 0.9f,
                       "SubC VisBuffer mesh A Stage 1 extract failed");
        M24_DBUF_CHECK(stage1Masks[visBIdx] == 0u && stage1Nrm[visBIdx].z > 0.9f,
                       "SubC VisBuffer mesh B opt-out 0u mask failed");
        M24_DBUF_CHECK(stage1Masks[cutIdx] == 0x0F0F0F0Fu, "SubC arbitrated cutout graph mask failed");
        M24_DBUF_CHECK(stage1Masks[skelIdx] == 0x55555555u, "SubC arbitrated skeletal mask failed");
        M24_DBUF_CHECK(stage1Masks[skyIdx] == 0u && stage1Nrm[skyIdx].w < 0.5f, "SubC sky pixel clear failed");
        M24_DBUF_CHECK(postNrm[visAIdx].w > 0.5f && postNrm[skelIdx].w > 0.5f,
                       "SubC post-opaque OpaqueSceneNormal missing VisBuffer or skeletal normals");

        std::cout << "  PASS SubtestC Hybrid Visibility Stage 1 Extract + Arbitration (diffVis=" << diffVis << ")\n";
        return true;
    }

    bool RunSubtestD_OpaqueVFXMeshStage1Coverage(RHIDevice& device, RHISceneRenderer& renderer) {
        auto cube = RHIMesh::CreateCube(1.0f);
        M24_DBUF_CHECK(cube && cube->IsValid(), "SubD cube invalid");

        RenderWorld world{};
        world.SceneRevision = 4u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.6f, 0.8f));
        world.DirectionalLight->Intensity = 1.7f;
        world.DirectionalLight->AmbientIntensity = 0.35f;
        world.DirectionalLight->CastsShadows = false;

        RenderVFXEmitterBatch batch{};
        batch.EntityID = 901u;
        batch.EntityUUID = 901u;
        batch.ParticleOffset = 0u;
        batch.ParticleCount = 1u;
        batch.HeaderIndex = 0u;
        batch.GeometryMode = VFXGeometryMode::Mesh;
        batch.BlendMode = VFXBlendMode::Cutout;
        batch.ShadingModel = VFXShadingModel::StandardPBR;
        batch.IsOpaqueOrCutoutMesh = true;
        batch.BoundsMin = { -1.0f, -1.0f, -5.0f };
        batch.BoundsMax = { 1.0f, 1.0f, -3.0f };
        batch.HasValidBounds = true;
        batch.MeshAsset = cube;
        batch.MeshView = cube->CaptureView();
        batch.Material.BlendMode = VFXBlendMode::Cutout;
        batch.Material.ShadingModel = VFXShadingModel::StandardPBR;
        batch.Material.BaseColor = { 0.25f, 0.85f, 0.4f, 1.0f };
        batch.Material.AlphaCutoff = 0.5f;
        batch.Material.DepthWrite = true;

        VFXEmitterHeader hdr{};
        hdr.AtlasAndSoftParams = { 1.0f, 1.0f, 2.0f, 0.5f };
        hdr.ModeFlags = { 0u, 0u, 3u, 0u };

        VFXRenderParticle p{};
        p.Position = { 0.0f, 0.0f, -4.0f };
        p.ScaleX = 1.0f;
        p.ScaleY = 1.0f;
        p.ScaleZ = 1.0f;
        VFXPackQuatSnorm16(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), p.QuatSnorm16_XY, p.QuatSnorm16_ZW);
        p.ColorRG_Half = VFXPackHalf2(1.0f, 1.0f);
        p.ColorBA_Half = VFXPackHalf2(1.0f, 1.0f);
        p.AgeAndSubBlend_Half2 = VFXPackHalf2(0.1f, 0.0f);

        world.VFX.EmitterHeaders.push_back(hdr);
        world.VFX.Particles.push_back(p);
        world.VFX.Batches.push_back(batch);
        world.Decals.push_back(MakeWorldDecal(603u, { 0.0f, 0.0f, -4.0f }, { 4.0f, 4.0f, 4.0f }));

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubD_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubD_Depth")),
                       "SubD target init failed");

        PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableParticles = true;
        settings.EnableDecals = false;
        settings.EnableGTAO = true;
        settings.EnableToneMapping = false;
        settings.EnableSkybox = false;
        settings.EnableShadows = false;
        settings.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, settings, W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubD ViewTargets failed");

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD ref render failed");
        const auto refImg = ReadbackRGBA8(colorTex);

        settings.EnableDecals = true;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD Stage 1 VFX mesh render failed");
        const auto vfxImg = ReadbackRGBA8(colorTex);
        const float diffVfx = MeanRGBDiff(vfxImg, refImg);
        M24_DBUF_CHECK(diffVfx < 0.025f, "SubD opaque VFX mesh Stage 1 parity mismatch: diff=" + std::to_string(diffVfx));

        const auto stage1Nrm = ReadbackRGBA16F(*renderer.GetLastStage1ReceiverNormalTexture(), RHIResourceLayout::ShaderResource);
        const auto stage1Masks = ReadbackR32UInt(*renderer.GetLastStage1ReceiverLayerMaskTexture(), RHIResourceLayout::ShaderResource);
        uint32_t cx = 0u, cy = 0u;
        ProjectWorldPoint(cam, W, H, { 0.0f, 0.0f, -3.5f }, cx, cy);
        const size_t cIdx = static_cast<size_t>(cy) * W + cx;
        M24_DBUF_CHECK(stage1Nrm[cIdx].z > 0.9f && stage1Nrm[cIdx].w > 0.5f && stage1Masks[cIdx] == 0u,
                       "SubD opaque VFX mesh must write Stage 1 normal and 0u decal opt-out mask");

        std::cout << "  PASS SubtestD Opaque VFX Mesh Stage 1 Coverage (diffVfx=" << diffVfx << ")\n";
        return true;
    }

    bool RunSubtestE_ClusteredTileCullMaskClippingOverlapAndChannels(RHIType backend,
                                                                      RHIDevice& device,
                                                                      RHISceneRenderer& renderer,
                                                                      const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";

        // Uniform linear-value textures plus tilted tangent-space normal maps for CPU-vs-GPU DBuffer parity.
        const std::string nrmARel = "m24_decal_buffer_temp/m24_subE_nrmA_" + tag + ".tga";
        const std::string nrmBRel = "m24_decal_buffer_temp/m24_subE_nrmB_" + tag + ".tga";
        const std::string rghARel = "m24_decal_buffer_temp/m24_subE_rghA_" + tag + ".tga";
        const std::string mtlARel = "m24_decal_buffer_temp/m24_subE_mtlA_" + tag + ".tga";
        const auto writeUniformTGA = [&](const std::string& rel, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            return WriteCustomTGA(tempDir / std::filesystem::path(rel).filename(), 4u, 4u,
                [&](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> { return { r, g, b, a }; });
        };
        // Normal A: tangent-space tilt +X (tsN ~ normalize(0.6, 0.0, 0.8) -> encoded (~204, 128, 230, 255))
        // Normal B: tangent-space tilt +Y (tsN ~ normalize(0.0, 0.6, 0.8) -> encoded (~128, 204, 230, 255))
        M24_DBUF_CHECK(writeUniformTGA(nrmARel, 204u, 128u, 230u, 255u) &&
                       writeUniformTGA(nrmBRel, 128u, 204u, 230u, 255u) &&
                       writeUniformTGA(rghARel, 204u, 204u, 204u, 255u) &&
                       writeUniformTGA(mtlARel, 153u, 153u, 153u, 255u),
                       "SubE write uniform TGA textures failed");

        const std::string matBotRel = "m24_decal_buffer_temp/m24_subE_flat_bot_" + tag + ".kiteasset";
        const std::string matTopRel = "m24_decal_buffer_temp/m24_subE_flat_top_" + tag + ".kiteasset";
        const std::string matChRel  = "m24_decal_buffer_temp/m24_subE_flat_ch_" + tag + ".kiteasset";
        const auto flatMatBody = [](float r, float g, float b, float a, float rough, float metal,
                                    const std::string& nrm, const std::string& rgh, const std::string& mtl) {
            std::string s = "MaterialAsset:\n  SurfaceType: Opaque\n";
            s += "  AlbedoColor: [" + std::to_string(r) + ", " + std::to_string(g) + ", " +
                 std::to_string(b) + ", " + std::to_string(a) + "]\n";
            s += "  Roughness: " + std::to_string(rough) + "\n";
            s += "  Metallic: " + std::to_string(metal) + "\n";
            s += "  NormalStrength: 1.0\n";
            if (!nrm.empty()) s += "  NormalMap: " + nrm + "\n";
            if (!rgh.empty()) s += "  RoughnessMap: " + rgh + "\n";
            if (!mtl.empty()) s += "  MetallicMap: " + mtl + "\n";
            return s;
        };
        M24_DBUF_CHECK(WriteTextFile(tempDir / std::filesystem::path(matBotRel).filename(),
                                     flatMatBody(0.8f, 0.12f, 0.1f, 0.5f, 1.0f, 1.0f, nrmARel, rghARel, mtlARel)) &&
                       WriteTextFile(tempDir / std::filesystem::path(matTopRel).filename(),
                                     flatMatBody(0.15f, 0.85f, 0.35f, 0.6f, 0.25f, 0.9f, nrmBRel, "", "")) &&
                       WriteTextFile(tempDir / std::filesystem::path(matChRel).filename(),
                                     flatMatBody(0.25f, 0.45f, 0.95f, 0.8f, 0.72f, 0.36f, nrmARel, "", "")),
                       "SubE write flat PBR .kiteasset files failed");

        // Receiver slabs on z = -4.0 plane:
        // Left CDAG VisBuffer slab (-2.2, 0, -4.0) with mask 0x01;
        // Center Forward slab (0.0, 0, -4.0) with mask 0x03 (both 0x01 and 0x02!);
        // Right Forward opt-out slab (+2.2, 0, -4.0) with mask 0x00;
        // Separate back-Z slab (-2.2, -1.0, -4.85) with mask 0x01 behind Z-clipping bound of decal.
        auto* arena = renderer.GetGeometryArena();
        CDAGAdmittedMesh cdagSlab{};
        M24_DBUF_CHECK(CreateCDAGSurfaceMesh(arena, 924101ull, "M24_SubE_VisSlab", 6, 0.95f, 0.95f, 0.0f, cdagSlab),
                       "SubE VisBuffer slab build failed");
        auto fwdWall = RHIMesh::CreateFromRaw(
            { { -1.2f, -1.0f, 0.0f }, { 1.2f, -1.0f, 0.0f }, { 1.2f, 1.0f, 0.0f }, { -1.2f, 1.0f, 0.0f } },
            { 0u, 1u, 2u, 0u, 2u, 3u },
            std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
            { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
            glm::vec4(1.0f),
            "M24_SubE_FwdSlab");
        M24_DBUF_CHECK(fwdWall && fwdWall->IsValid(), "SubE fwd wall mesh invalid");

        RHIMaterialDesc md{};
        md.ShadingModel = RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.65f, 0.65f, 0.68f, 1.0f };
        md.Roughness = 0.5f;
        auto recvMat = std::make_shared<RHIMaterial>(md);

        RenderWorld world{};
        world.SceneRevision = 10u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 0.85f));
        world.DirectionalLight->Intensity = 1.6f;
        world.DirectionalLight->AmbientIntensity = 0.25f;
        world.DirectionalLight->CastsShadows = false;

        RenderMeshInstance visInst{};
        visInst.EntityID = 701u;
        visInst.StableUUID = 701u;
        visInst.NativeMesh = cdagSlab.Mesh;
        visInst.NativeView = cdagSlab.Mesh->CaptureView();
        visInst.WorldTransform = glm::translate(glm::mat4(1.0f), { -2.2f, 0.0f, -4.0f });
        visInst.Material.RHIMaterialAsset = recvMat;
        visInst.Material.AlbedoColor = md.BaseColor;
        visInst.DecalReceiverMask = 0x01u;
        visInst.CastsShadows = false;
        world.Meshes.push_back(visInst);

        RenderMeshInstance centerInst{};
        centerInst.EntityID = 702u;
        centerInst.StableUUID = 702u;
        centerInst.NativeMesh = fwdWall;
        centerInst.NativeView = fwdWall->CaptureView();
        centerInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.0f });
        centerInst.Material.RHIMaterialAsset = recvMat;
        centerInst.Material.AlbedoColor = md.BaseColor;
        centerInst.DecalReceiverMask = 0x03u;
        centerInst.CastsShadows = false;
        world.Meshes.push_back(centerInst);

        RenderMeshInstance optOutInst = centerInst;
        optOutInst.EntityID = 703u;
        optOutInst.StableUUID = 703u;
        optOutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 2.3f, 0.0f, -4.0f });
        optOutInst.DecalReceiverMask = 0x00u;
        world.Meshes.push_back(optOutInst);

        // Decals intentionally pushed in non-sorted order in world.Decals:
        // D0 (Entity 710): VisBuffer mask test + Z/XY clip bounds + flat bot overlap at (-0.1, 0, -4.0)
        // D1 (Entity 711): Depth-culled in-front decal at (-2.85, 0.45, -1.35) -> never touches z=-4.0 tiles
        // D2 (Entity 712): Overlap top decal at (+0.15, 0, -4.0), higher SortOrder (20 vs 10), mask 0x02 (skips VisSlab!)
        // D3 (Entity 713): BaseColor-only partial channel at (-2.2, +0.48, -4.0), mask 0x01
        // D4 (Entity 714): Normal-only partial channel at (-2.2, -0.48, -4.0), mask 0x01
        // D5 (Entity 715): Roughness-only partial channel at (-1.6, 0.0, -4.0), mask 0x01
        auto makeFlat = [&](uint32_t id, glm::vec3 c, glm::vec3 ext, const std::string& mp,
                            int32_t sortOrd, int32_t prio, uint32_t mask,
                            DecalChannelMask ch, DecalNormalBlendMode nb) {
            RenderDecalVolume d = MakeWorldDecal(id, c, ext);
            d.MaterialPath = mp;
            d.SortOrder = sortOrd;
            d.Priority = prio;
            d.LayerMask = mask;
            d.ChannelMask = ch;
            d.NormalBlendMode = nb;
            d.AngleFadeStart = 0.0f;
            d.AngleFadeEnd = 0.0f;
            return d;
        };

        // Notice D2 has higher SortOrder (20) pushed FIRST vs D0 SortOrder (10) pushed LATER to verify ascending SortOrder!
        const auto d2 = makeFlat(712u, { 0.15f, 0.0f, -4.0f }, { 0.8f, 0.8f, 0.6f }, matTopRel,
                                 20, 20, 0x02u, DecalChannelMask::All, DecalNormalBlendMode::LinearBlend);
        const auto d1DepthCulled = makeFlat(711u, { -2.85f, 0.45f, -1.35f }, { 0.4f, 0.4f, 0.45f }, matBotRel,
                                            15, 15, 0x01u, DecalChannelMask::All, DecalNormalBlendMode::ReorientedNormalMapping);
        const auto d0 = makeFlat(710u, { -0.15f, 0.0f, -4.0f }, { 0.9f, 0.8f, 0.6f }, matBotRel,
                                 10, 10, 0x01u, DecalChannelMask::All, DecalNormalBlendMode::ReorientedNormalMapping);
        const auto d3Alb = makeFlat(713u, { -2.2f, 0.48f, -4.0f }, { 0.6f, 0.4f, 0.6f }, matChRel,
                                    30, 30, 0x01u, DecalChannelMask::BaseColor, DecalNormalBlendMode::ReorientedNormalMapping);
        const auto d4Nrm = makeFlat(714u, { -2.2f, -0.48f, -4.0f }, { 0.6f, 0.4f, 0.6f }, matChRel,
                                    31, 31, 0x01u, DecalChannelMask::Normal, DecalNormalBlendMode::LinearBlend);
        const auto d5Rgh = makeFlat(715u, { -1.6f, 0.0f, -4.0f }, { 0.5f, 0.5f, 0.6f }, matChRel,
                                    32, 32, 0x01u, DecalChannelMask::Roughness, DecalNormalBlendMode::ReorientedNormalMapping);
        // Right-side decal overlapping center/right: mask 0x02 should exclude VisSlab (0x01) AND optOut (0x00)
        const auto d6MaskExcl = makeFlat(716u, { 0.4f, 0.0f, -4.0f }, { 5.2f, 0.6f, 0.6f }, matTopRel,
                                         5, 5, 0x02u, DecalChannelMask::BaseColor, DecalNormalBlendMode::LinearBlend);

        world.Decals = { d2, d1DepthCulled, d0, d3Alb, d4Nrm, d5Rgh, d6MaskExcl };

        constexpr uint32_t W = 320u;
        constexpr uint32_t H = 160u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubE_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubE_Depth")),
                       "SubE target init failed");

        PerspectiveCamera cam(62.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;
        settings.EnableDecals = true;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableToneMapping = false;
        settings.EnableSkybox = false;
        settings.EnableShadows = false;
        settings.EnableParticles = false;
        settings.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, settings, W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubE ViewTargets failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE render failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                       renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                       "SubE expected NativeDBuffer + VisibilityBufferActive");

        const auto dbLayout = renderer.GetLastDecalDBufferResourceLayout();
        const auto* dbBaseTex = renderer.GetLastDecalDBufferBaseColorTexture();
        const auto* dbNrmTex  = renderer.GetLastDecalDBufferNormalTexture();
        const auto* dbRmTex   = renderer.GetLastDecalDBufferRoughMetalTexture();
        const auto* corrTex   = renderer.GetLastDecalCorrespondenceTexture();
        M24_DBUF_CHECK(dbBaseTex && dbNrmTex && dbRmTex && corrTex, "SubE missing DBuffer textures");

        const auto dbBase = ReadbackRGBA16F(*dbBaseTex, dbLayout);
        const auto dbNrm  = ReadbackRGBA16F(*dbNrmTex, dbLayout);
        const auto dbRm   = ReadbackRGBA8(*dbRmTex, dbLayout);
        const auto dbCorr = ReadbackR32UInt(*corrTex, dbLayout);

        std::vector<uint32_t> tileCounts, tileIndices;
        DecalOverflowTelemetry tileTele{};
        uint32_t tilesX = 0u, tilesY = 0u;
        M24_DBUF_CHECK(renderer.ReadbackLastDecalTileCullForTest(tileCounts, tileIndices, tileTele, &tilesX, &tilesY),
                       "SubE tile cull readback failed");

        // Verify depth-bounded tile culling: D1 is in-frustum in front of (-2.85, 0.45, -4.0) but never overlaps z=-4.0!
        const uint32_t skyTileIdx = 0u; // top-left corner has no geometry
        M24_DBUF_CHECK(tileCounts[skyTileIdx] == 0u, "SubE sky tile must have 0 decals, got " + std::to_string(tileCounts[skyTileIdx]));
        uint32_t depthTestPx = 0u, depthTestPy = 0u;
        M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -2.85f, 0.45f, -4.0f }, depthTestPx, depthTestPy), "SubE depth point");
        const uint32_t depthTestTile = (depthTestPy / kDecalTileSizePx) * tilesX + (depthTestPx / kDecalTileSizePx);
        M24_DBUF_CHECK(tileCounts[depthTestTile] == 0u,
                       "SubE depth-bounded tile cull failed: expected 0 decals on tile behind D1 (-2.85,0.45,-4), got " +
                       std::to_string(tileCounts[depthTestTile]));

        // Center overlap tile covers D6 (sort 5), D0 (sort 10), D2 (sort 20):
        uint32_t ovPx = 0u, ovPy = 0u;
        M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { 0.05f, 0.0f, -4.0f }, ovPx, ovPy), "SubE overlap project");
        const uint32_t ovTile = (ovPy / kDecalTileSizePx) * tilesX + (ovPx / kDecalTileSizePx);
        M24_DBUF_CHECK(tileCounts[ovTile] == 3u,
                       "SubE expected exact tile decal count 3 at center overlap tile, got " + std::to_string(tileCounts[ovTile]));

        // Build exact CPU reference specs for all decals sorted in ascending SortOrder
        CpuDecalMaterialSpec specBot{};
        specBot.BaseColor = { 0.8f, 0.12f, 0.1f, 0.5f };
        specBot.Roughness = 1.0f;
        specBot.Metallic = 1.0f;
        specBot.NormalStrength = 1.0f;
        specBot.HasNormalTex = true;
        specBot.HasRoughTex = true;
        specBot.HasMetalTex = true;
        specBot.NormalTexEncoded = { glm::vec4(204u / 255.0f, 128u / 255.0f, 230u / 255.0f, 1.0f) };
        specBot.RoughTexLinear = { glm::vec4(204u / 255.0f) };
        specBot.MetalTexLinear = { glm::vec4(153u / 255.0f) };

        CpuDecalMaterialSpec specTop{};
        specTop.BaseColor = { 0.15f, 0.85f, 0.35f, 0.6f };
        specTop.Roughness = 0.25f;
        specTop.Metallic = 0.9f;
        specTop.NormalStrength = 1.0f;
        specTop.HasNormalTex = true;
        specTop.NormalTexEncoded = { glm::vec4(128u / 255.0f, 204u / 255.0f, 230u / 255.0f, 1.0f) };

        CpuDecalMaterialSpec specCh{};
        specCh.BaseColor = { 0.25f, 0.45f, 0.95f, 0.8f };
        specCh.Roughness = 0.72f;
        specCh.Metallic = 0.36f;
        specCh.NormalStrength = 1.0f;
        specCh.HasNormalTex = true;
        specCh.NormalTexEncoded = { glm::vec4(204u / 255.0f, 128u / 255.0f, 230u / 255.0f, 1.0f) };

        auto keyFor = [](const RenderDecalVolume& d) {
            const uint64_t sid = static_cast<uint64_t>(d.StableUUID);
            return (sid != 0ull) ? static_cast<uint32_t>((sid ^ (sid >> 32u)) & 0xFFFFFFFFu) : d.EntityID;
        };
        std::vector<CpuDecalEvalEntry> cpuOrdered = {
            { d6MaskExcl, specTop, keyFor(d6MaskExcl) },
            { d0, specBot, keyFor(d0) },
            { d1DepthCulled, specBot, keyFor(d1DepthCulled) },
            { d2, specTop, keyFor(d2) },
            { d3Alb, specCh, keyFor(d3Alb) },
            { d4Nrm, specCh, keyFor(d4Nrm) },
            { d5Rgh, specCh, keyFor(d5Rgh) },
        };
        std::sort(cpuOrdered.begin(), cpuOrdered.end(),
            [](const CpuDecalEvalEntry& a, const CpuDecalEvalEntry& b) {
                return a.Decal.SortOrder < b.Decal.SortOrder;
            });

        auto checkPlaneSample = [&](const char* label, const glm::vec3& sampleWP, uint32_t recvMask) -> bool {
            uint32_t px = 0u, py = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, sampleWP, px, py), std::string(label) + ": out of screen");
            glm::vec3 rOrig{}, rDir{}, exactWP{};
            RayFromPixelCenter(cam, W, H, px, py, rOrig, rDir);
            M24_DBUF_CHECK(IntersectRayPlaneZ(rOrig, rDir, -4.0f, exactWP), std::string(label) + ": ray plane fail");
            const CpuDecalRefResult ref = EvaluateCpuDecalReference(cpuOrdered, exactWP, { 0.0f, 0.0f, 1.0f }, recvMask, cam.GetPosition());
            const size_t idx = static_cast<size_t>(py) * W + px;
            const glm::vec4 gBase = dbBase[idx];
            const glm::vec4 gNrm  = dbNrm[idx];
            const glm::vec4 gRm   = dbRm[idx];
            const uint32_t gCorr  = dbCorr[idx];
            const float diffBase = glm::length(gBase - ref.BaseColor);
            const float diffRm   = glm::length(gRm - ref.RoughMetalWeight);
            const float diffNrmA = std::abs(gNrm.a - ref.Normal.a);
            M24_DBUF_CHECK(diffBase < 0.015f,
                           std::string(label) + " DBufferBaseColor mismatch: diff=" + std::to_string(diffBase));
            M24_DBUF_CHECK(diffRm < 0.025f,
                           std::string(label) + " DBufferRoughMetalWeight mismatch: diff=" + std::to_string(diffRm));
            M24_DBUF_CHECK(diffNrmA < 0.015f,
                           std::string(label) + " DBufferNormal.a mismatch");
            if (ref.Normal.a > 1e-4f) {
                const float nDot = glm::dot(glm::normalize(glm::vec3(gNrm)), glm::vec3(ref.Normal));
                M24_DBUF_CHECK(nDot > 0.995f, std::string(label) + " DBufferNormal dir mismatch, dot=" + std::to_string(nDot));
            }
            M24_DBUF_CHECK(gCorr == ref.CorrespondenceHash,
                           std::string(label) + " CorrespondenceHash mismatch: gpu=" + std::to_string(gCorr) +
                           " cpu=" + std::to_string(ref.CorrespondenceHash));
            return true;
        };

        // 1. Ordered multi-decal overlap (D6 -> D0 -> D2) & single layers (D0-only left, D2-only right):
        M24_DBUF_CHECK(checkPlaneSample("OverlapCenter", { 0.05f, 0.0f, -4.0f }, 0x03u) &&
                       checkPlaneSample("BotOnlyLeft", { -0.45f, 0.34f, -4.0f }, 0x03u) &&
                       checkPlaneSample("TopOnlyRight", { 0.42f, -0.34f, -4.0f }, 0x03u),
                       "SubE overlap parity check failed");
        // 2. OBB Clipping boundaries (strictly inside 0.43 vs strictly outside 0.56 along X and Y):
        M24_DBUF_CHECK(checkPlaneSample("ClipInsideTop", { 0.15f, 0.34f, -4.0f }, 0x03u) &&
                       checkPlaneSample("ClipOutsideTop", { 0.15f, 0.48f, -4.0f }, 0x03u) &&
                       checkPlaneSample("ClipOutsideRight", { 0.65f, -0.35f, -4.0f }, 0x03u),
                       "SubE OBB clip boundary check failed");
        // 3. Receiver mask exclusions (VisBuffer GPUInstanceData.w=0x01 excludes d6/d2=0x02; optOut slab=0x00 excludes all):
        M24_DBUF_CHECK(checkPlaneSample("VisMaskExcludeD6", { -1.9f, -0.1f, -4.0f }, 0x01u) &&
                       checkPlaneSample("OptOutMask0", { 2.0f, 0.0f, -4.0f }, 0x00u),
                       "SubE receiver mask exclusion check failed");
        // 4. Partial-channel passthrough (BaseColor only, Normal+replaceWeight only, RoughMetal only):
        M24_DBUF_CHECK(checkPlaneSample("PartialBaseColorOnly", { -2.2f, 0.48f, -4.0f }, 0x01u) &&
                       checkPlaneSample("PartialNormalOnly", { -2.2f, -0.48f, -4.0f }, 0x01u) &&
                       checkPlaneSample("PartialRoughOnly", { -1.6f, 0.0f, -4.0f }, 0x01u),
                       "SubE partial-channel passthrough check failed");

        // Sky pixel sanity (0 out-of-bounds writes):
        const size_t skyIdx = static_cast<size_t>(4u) * W + 4u;
        M24_DBUF_CHECK(dbBase[skyIdx] == glm::vec4(0.0f) && dbNrm[skyIdx] == glm::vec4(0.0f) &&
                       dbRm[skyIdx] == glm::vec4(0.0f) && dbCorr[skyIdx] == 0u,
                       "SubE sky pixel corrupted");

        std::cout << "  PASS SubtestE TileCull + ReceiverMasks + Clipping + Overlap + PartialChannels" << std::endl;
        return true;
    }

    bool RunSubtestF_CurvedGramSchmidtTBNMaterialGraphAndFades(RHIType backend,
                                                              RHIDevice& device,
                                                              RHISceneRenderer& renderer,
                                                              const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";

        const std::string albRel = "m24_decal_buffer_temp/m24_subF_quad_alb_" + tag + ".tga";
        const std::string nrmRel = "m24_decal_buffer_temp/m24_subF_ts_nrm_" + tag + ".tga";
        const std::string rghRel = "m24_decal_buffer_temp/m24_subF_rgh_" + tag + ".tga";
        const std::string mgOkRel  = "m24_decal_buffer_temp/m24_subF_graph_ok_" + tag + ".kiteasset";
        const std::string mgBadRel = "m24_decal_buffer_temp/m24_subF_graph_bad_" + tag + ".kiteasset";

        // 16x16 quadrant albedo (all bytes 0 or 255 so sRGB == Linear exactly without gamma drift)
        M24_DBUF_CHECK(WriteCustomTGA(tempDir / std::filesystem::path(albRel).filename(), 16u, 16u,
            [](uint16_t x, uint16_t y, uint16_t w, uint16_t h) -> std::array<uint8_t, 4> {
                const uint8_t r = (x >= w / 2u) ? 255u : 0u;
                const uint8_t g = (y >= h / 2u) ? 255u : 0u;
                const uint8_t b = 255u;
                return { r, g, b, 255u };
            }), "SubF write quadrant albedo TGA failed");
        // Constant tangent-space normal tsN = normalize(0.5, 0.3, 0.8124) -> encoded (191, 166, 231, 255)
        M24_DBUF_CHECK(WriteCustomTGA(tempDir / std::filesystem::path(nrmRel).filename(), 8u, 8u,
            [](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
                return { 191u, 166u, 231u, 255u };
            }), "SubF write tangent normal TGA failed");
        M24_DBUF_CHECK(WriteCustomTGA(tempDir / std::filesystem::path(rghRel).filename(), 8u, 8u,
            [](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
                return { 102u, 102u, 102u, 255u };
            }), "SubF write roughness TGA failed");

        MaterialGraphDiagnostic mgDiag{};
        M24_DBUF_CHECK(MaterialGraph::Save(tempDir / std::filesystem::path(mgOkRel).filename(),
                                           MakeDecalGraphDoc("M24DecalGraphOk_" + tag, 924201ull, albRel, nrmRel, rghRel, 0.45f, false),
                                           &mgDiag),
                       "SubF save valid decal MaterialGraph failed: " + mgDiag.Message);
        M24_DBUF_CHECK(MaterialGraph::Save(tempDir / std::filesystem::path(mgBadRel).filename(),
                                           MakeDecalGraphDoc("M24DecalGraphBad_" + tag, 924202ull, albRel, "", "", 0.0f, true),
                                           &mgDiag),
                       "SubF save ineligible decal MaterialGraph failed: " + mgDiag.Message);

        // Smooth curved hemispherical CDAG dome (R=1.6, centered at {0, 0, -4.0}, spanning [-1.15, 1.15])
        // plus two distant comparison quads for distance fade & grazing fade checks.
        auto* arena = renderer.GetGeometryArena();
        CDAGAdmittedMesh domeCDAG{};
        M24_DBUF_CHECK(CreateCDAGSurfaceMesh(arena, 924205ull, "M24_SubF_CurvedDome", 20, 1.15f, 1.15f, 1.6f, domeCDAG),
                       "SubF curved dome CDAG failed");
        auto wallQuad = RHIMesh::CreateFromRaw(
            { { -0.6f, -0.6f, 0.0f }, { 0.6f, -0.6f, 0.0f }, { 0.6f, 0.6f, 0.0f }, { -0.6f, 0.6f, 0.0f } },
            { 0u, 1u, 2u, 0u, 2u, 3u },
            std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
            { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
            glm::vec4(1.0f),
            "M24_SubF_DistWall");
        M24_DBUF_CHECK(wallQuad && wallQuad->IsValid(), "SubF wall quad invalid");

        RHIMaterialDesc md{};
        md.ShadingModel = RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.6f, 0.6f, 0.6f, 1.0f };
        md.Roughness = 0.5f;
        auto recvMat = std::make_shared<RHIMaterial>(md);

        RenderWorld world{};
        world.SceneRevision = 11u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.3f, 0.5f, 0.8f));
        world.DirectionalLight->Intensity = 1.6f;
        world.DirectionalLight->AmbientIntensity = 0.25f;
        world.DirectionalLight->CastsShadows = false;

        const glm::vec3 domeCenter{ 0.0f, 0.0f, -4.5f };
        constexpr float domeRadius = 1.6f;
        RenderMeshInstance domeInst{};
        domeInst.EntityID = 801u;
        domeInst.StableUUID = 801u;
        domeInst.NativeMesh = domeCDAG.Mesh;
        domeInst.NativeView = domeCDAG.Mesh->CaptureView();
        domeInst.WorldTransform = glm::translate(glm::mat4(1.0f), domeCenter);
        domeInst.Material.RHIMaterialAsset = recvMat;
        domeInst.Material.AlbedoColor = md.BaseColor;
        domeInst.DecalReceiverMask = 0xFFFFFFFFu;
        domeInst.CastsShadows = false;
        world.Meshes.push_back(domeInst);

        // Far wall for distance-fade test (at z = -7.0 -> dist from cam (0,0,1.5) is ~8.5)
        RenderMeshInstance farWall{};
        farWall.EntityID = 802u;
        farWall.StableUUID = 802u;
        farWall.NativeMesh = wallQuad;
        farWall.NativeView = wallQuad->CaptureView();
        farWall.WorldTransform = glm::translate(glm::mat4(1.0f), { 2.8f, 0.0f, -7.0f });
        farWall.Material.RHIMaterialAsset = recvMat;
        farWall.Material.AlbedoColor = md.BaseColor;
        farWall.DecalReceiverMask = 0xFFFFFFFFu;
        farWall.CastsShadows = false;
        world.Meshes.push_back(farWall);

        // Decal 1: Projected MaterialGraph on rotated OBB (22 deg around Z) across curved dome with grazing-angle fade
        RenderDecalVolume domeDecal{};
        domeDecal.EntityID = 810u;
        domeDecal.StableUUID = 810u;
        const glm::mat4 rotDec = glm::rotate(glm::mat4(1.0f), glm::radians(22.0f), { 0.0f, 0.0f, 1.0f });
        domeDecal.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.4f }) * rotDec,
                                              { 2.6f, 2.6f, 2.4f });
        domeDecal.WorldToLocal = glm::inverse(domeDecal.WorldTransform);
        domeDecal.BoundsCenter = { 0.0f, 0.0f, -3.4f };
        domeDecal.BoundsRadius = 0.5f * glm::length(glm::vec3(2.6f, 2.6f, 2.4f));
        domeDecal.MaterialPath = mgOkRel;
        domeDecal.FadeDistance = 200.0f;
        domeDecal.FadeRange = 20.0f;
        domeDecal.AngleFadeStart = 0.80f;
        domeDecal.AngleFadeEnd = 0.92f;
        domeDecal.SortOrder = 10;
        domeDecal.Priority = 10;
        domeDecal.LayerMask = 0xFFFFFFFFu;

        // Decal 2: Distance-faded decal on far wall (cam dist ~8.5 -> FadeDistance=7.5, FadeRange=2.0 -> 50% distance fade)
        RenderDecalVolume distDecal = MakeWorldDecal(811u, { 2.8f, 0.0f, -7.0f }, { 1.0f, 1.0f, 0.6f });
        distDecal.MaterialPath = mgOkRel;
        distDecal.FadeDistance = 7.5f;
        distDecal.FadeRange = 2.0f;
        distDecal.AngleFadeStart = 0.0f;
        distDecal.AngleFadeEnd = 0.0f;
        distDecal.SortOrder = 11;
        distDecal.Priority = 11;

        // Decal 3: Ineligible MaterialGraph (uses Clearcoat) + missing material decal -> skipped gracefully with diagnostic
        RenderDecalVolume badDecal = MakeWorldDecal(812u, { 0.0f, 0.0f, -3.4f }, { 0.5f, 0.5f, 0.5f });
        badDecal.MaterialPath = mgBadRel;
        badDecal.SortOrder = 99;
        badDecal.Priority = 99;

        world.Decals = { domeDecal, distDecal, badDecal };

        constexpr uint32_t W = 320u;
        constexpr uint32_t H = 160u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubF_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubF_Depth")),
                       "SubF target init failed");

        PerspectiveCamera cam(60.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;
        settings.EnableDecals = true;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableToneMapping = false;
        settings.EnableSkybox = false;
        settings.EnableShadows = false;
        settings.EnableParticles = false;
        settings.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, settings, W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubF ViewTargets failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings, nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubF render failed");

        // Verify ineligible MaterialGraph decal produced a non-crashing diagnostic fallback while valid decals proceeded
        const auto& frameDiag = renderer.GetDiagnostics().GetFrame();
        bool sawIneligibleDiag = false;
        for (const auto& fb : frameDiag.Fallbacks) {
            if (fb.find("DECAL_MAT_") != std::string::npos) {
                sawIneligibleDiag = true;
                break;
            }
        }
        M24_DBUF_CHECK(sawIneligibleDiag, "SubF expected DECAL_MAT_* diagnostic for ineligible Clearcoat MaterialGraph decal");

        const auto dbLayout = renderer.GetLastDecalDBufferResourceLayout();
        const auto dbBase = ReadbackRGBA16F(*renderer.GetLastDecalDBufferBaseColorTexture(), dbLayout);
        const auto dbNrm  = ReadbackRGBA16F(*renderer.GetLastDecalDBufferNormalTexture(), dbLayout);
        const auto dbRm   = ReadbackRGBA8(*renderer.GetLastDecalDBufferRoughMetalTexture(), dbLayout);

        // Build CPU reference texture buffers matching SubF textures
        CpuDecalMaterialSpec specGraph{};
        specGraph.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        specGraph.Roughness = 1.0f;
        specGraph.Metallic = 0.45f;
        specGraph.NormalStrength = 1.0f;
        specGraph.HasAlbedoTex = true;
        specGraph.HasNormalTex = true;
        specGraph.HasRoughTex = true;
        specGraph.TexW = 16u;
        specGraph.TexH = 16u;
        specGraph.AlbedoTexLinear.resize(16u * 16u);
        for (uint16_t y = 0u; y < 16u; ++y) {
            for (uint16_t x = 0u; x < 16u; ++x) {
                specGraph.AlbedoTexLinear[static_cast<size_t>(y) * 16u + x] =
                    glm::vec4(x >= 8u ? 1.0f : 0.0f, y >= 8u ? 1.0f : 0.0f, 1.0f, 1.0f);
            }
        }
        specGraph.NormalTexEncoded = std::vector<glm::vec4>(16u * 16u, { 191u / 255.0f, 166u / 255.0f, 231u / 255.0f, 1.0f });
        specGraph.RoughTexLinear = std::vector<glm::vec4>(16u * 16u, glm::vec4(102u / 255.0f));

        const std::vector<CpuDecalEvalEntry> cpuList = {
            { domeDecal, specGraph, 810u },
            { distDecal, specGraph, 811u }
        };

        // Check multiple curved dome points across quadrants & grazing angles
        const std::array<glm::vec2, 5> domeXY = {{
            {  0.22f,  0.22f }, // near-apex: cosTheta ~ 0.98 -> full weight, strictly inside (+u, +v) quadrant
            { -0.42f,  0.32f }, // upper-left: quadrant (-u, +v) rotated + Gram-Schmidt tilted normal
            {  0.42f, -0.32f }, // lower-right: quadrant (+u, -v) + tilted normal
            { -0.78f,  0.0f  }, // intermediate grazing angle inside [0.80, 0.92]
            {  1.05f,  0.0f  }, // steep limb (cosTheta < 0.80) -> faded cleanly to 0
        }};
        for (size_t i = 0u; i < domeXY.size(); ++i) {
            const float x = domeXY[i].x;
            const float y = domeXY[i].y;
            const float z = domeCenter.z + std::sqrt(domeRadius * domeRadius - x * x - y * y);
            uint32_t px = 0u, py = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { x, y, z }, px, py), "SubF dome sample project fail");
            glm::vec3 rOrig{}, rDir{}, exactWP{}, exactGN{};
            RayFromPixelCenter(cam, W, H, px, py, rOrig, rDir);
            M24_DBUF_CHECK(IntersectRaySphere(rOrig, rDir, domeCenter, domeRadius, exactWP, exactGN), "SubF ray sphere fail");
            const CpuDecalRefResult ref = EvaluateCpuDecalReference(cpuList, exactWP, exactGN, 0xFFFFFFFFu, cam.GetPosition());
            const size_t idx = static_cast<size_t>(py) * W + px;
            const float diffBase = glm::length(dbBase[idx] - ref.BaseColor);
            const float diffRm   = glm::length(dbRm[idx] - ref.RoughMetalWeight);
            M24_DBUF_CHECK(diffBase < 0.025f, "SubF dome BaseColor mismatch at pt " + std::to_string(i) + ": " + std::to_string(diffBase));
            M24_DBUF_CHECK(diffRm < 0.025f, "SubF dome RoughMetal mismatch at pt " + std::to_string(i));
            M24_DBUF_CHECK(std::abs(dbNrm[idx].a - ref.Normal.a) < 0.025f, "SubF dome normal weight mismatch at pt " + std::to_string(i));
            if (ref.Normal.a > 0.1f) {
                const float nDot = glm::dot(glm::normalize(glm::vec3(dbNrm[idx])), glm::vec3(ref.Normal));
                M24_DBUF_CHECK(nDot > 0.99f,
                               "SubF curved Gram-Schmidt TBN orientation mismatch at pt " + std::to_string(i) +
                               ", dot=" + std::to_string(nDot));
            }
        }

        // Verify partial grazing-angle fade on sample #3 vs full weight on sample #0 and 0 at limb sample #4:
        {
            uint32_t pxMid = 0u, pyMid = 0u, pxLimb = 0u, pyLimb = 0u;
            const float zMid = domeCenter.z + std::sqrt(domeRadius * domeRadius - 0.78f * 0.78f);
            const float zLimb = domeCenter.z + std::sqrt(domeRadius * domeRadius - 1.05f * 1.05f);
            ProjectWorldPoint(cam, W, H, { -0.78f, 0.0f, zMid }, pxMid, pyMid);
            ProjectWorldPoint(cam, W, H, {  1.05f, 0.0f, zLimb }, pxLimb, pyLimb);
            const float aMid = dbBase[static_cast<size_t>(pyMid) * W + pxMid].a;
            const float aLimb = dbBase[static_cast<size_t>(pyLimb) * W + pxLimb].a;
            M24_DBUF_CHECK(aMid > 0.15f && aMid < 0.95f && aLimb < 0.02f,
                           "SubF expected smoothstep grazing fade on curved dome, mid=" + std::to_string(aMid) +
                           ", limb=" + std::to_string(aLimb));
        }

        // Verify distance fade on far wall (cam dist ~8.95m between FadeDistance 7.5 and 9.5 -> ~0.187)
        {
            uint32_t px = 0u, py = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { 2.8f, 0.0f, -7.0f }, px, py), "SubF far wall project fail");
            glm::vec3 rOrig{}, rDir{}, exactWP{};
            RayFromPixelCenter(cam, W, H, px, py, rOrig, rDir);
            M24_DBUF_CHECK(IntersectRayPlaneZ(rOrig, rDir, -7.0f, exactWP), "SubF far wall ray fail");
            const CpuDecalRefResult ref = EvaluateCpuDecalReference(cpuList, exactWP, { 0.0f, 0.0f, 1.0f }, 0xFFFFFFFFu, cam.GetPosition());
            const float gpuA = dbBase[static_cast<size_t>(py) * W + px].a;
            M24_DBUF_CHECK(gpuA > 0.10f && gpuA < 0.35f && std::abs(gpuA - ref.BaseColor.a) < 0.02f,
                           "SubF distance fade mismatch: gpu=" + std::to_string(gpuA) + " cpu=" + std::to_string(ref.BaseColor.a));
        }

        std::cout << "  PASS SubtestF Curved Gram-Schmidt TBN + MaterialGraph + Grazing/Distance Fades + Ineligible Diag" << std::endl;
        return true;
    }

    bool RunSubtestG_DeterministicOverflowAndBindlessTier0Downgrade(RHIType backend,
                                                                    RHIDevice& device,
                                                                    RHISceneRenderer& renderer,
                                                                    const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string matRedRel   = "m24_decal_buffer_temp/m24_subG_red_" + tag + ".kiteasset";
        const std::string matGreenRel = "m24_decal_buffer_temp/m24_subG_green_" + tag + ".kiteasset";
        const std::string matBlueRel  = "m24_decal_buffer_temp/m24_subG_blue_" + tag + ".kiteasset";
        auto writeFlatColor = [&](const std::string& rel, float r, float g, float b, float a) {
            return WriteTextFile(tempDir / std::filesystem::path(rel).filename(),
                "MaterialAsset:\n  SurfaceType: Opaque\n  AlbedoColor: [" +
                std::to_string(r) + ", " + std::to_string(g) + ", " + std::to_string(b) + ", " + std::to_string(a) +
                "]\n  Roughness: 0.5\n  Metallic: 0.0\n");
        };
        M24_DBUF_CHECK(writeFlatColor(matRedRel, 1.0f, 0.0f, 0.0f, 1.0f) &&
                       writeFlatColor(matGreenRel, 0.0f, 1.0f, 0.0f, 1.0f) &&
                       writeFlatColor(matBlueRel, 0.0f, 0.0f, 1.0f, 0.5f),
                       "SubG write flat overflow materials failed");

        auto wall = RHIMesh::CreateFromRaw(
            { { -1.4f, -1.0f, 0.0f }, { 1.4f, -1.0f, 0.0f }, { 1.4f, 1.0f, 0.0f }, { -1.4f, 1.0f, 0.0f } },
            { 0u, 1u, 2u, 0u, 2u, 3u },
            std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
            { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
            glm::vec4(1.0f),
            "M24_SubG_Wall");
        M24_DBUF_CHECK(wall && wall->IsValid(), "SubG wall invalid");

        RHIMaterialDesc md{};
        md.ShadingModel = RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.45f, 0.45f, 0.48f, 1.0f };
        auto recvMat = std::make_shared<RHIMaterial>(md);

        RenderWorld world{};
        world.SceneRevision = 12u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 0.85f));
        world.DirectionalLight->Intensity = 1.5f;
        world.DirectionalLight->AmbientIntensity = 0.25f;
        world.DirectionalLight->CastsShadows = false;

        RenderMeshInstance wallInst{};
        wallInst.EntityID = 901u;
        wallInst.StableUUID = 901u;
        wallInst.NativeMesh = wall;
        wallInst.NativeView = wall->CaptureView();
        wallInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.0f });
        wallInst.Material.RHIMaterialAsset = recvMat;
        wallInst.Material.AlbedoColor = md.BaseColor;
        wallInst.DecalReceiverMask = 0xFFFFFFFFu;
        wallInst.CastsShadows = false;
        world.Meshes.push_back(wallInst);

        // Push 280 overlapping decals (> 256 view limit AND > 32 per-tile limit) in permuted order:
        // - rank 0..247 (Priority 100..347): bright RED with huge SortOrder=9000 -> evicted by Priority before drawing!
        // - rank 248..277 (Priority 348..377): invisible opacity (Opacity=0) but still in tile culling list
        // - rank 279 (Priority 379, SortOrder 100): OPAQUE GREEN (retained #1 Priority, drawn UNDER rank 278!)
        // - rank 278 (Priority 378, SortOrder 200): HALF BLUE (retained #2 Priority, drawn ON TOP of rank 279!)
        world.Decals.resize(280u);
        for (uint32_t rank = 0u; rank < 280u; ++rank) {
            const uint32_t dstIdx = (rank * 97u) % 280u; // gcd(97, 280) == 1
            RenderDecalVolume d = MakeWorldDecal(1000u + rank, { 0.0f, 0.0f, -4.0f }, { 1.4f, 1.1f, 0.6f });
            d.Priority = 100 + static_cast<int32_t>(rank);
            d.AngleFadeStart = 0.0f;
            d.AngleFadeEnd = 0.0f;
            if (rank < 248u) {
                d.MaterialPath = matRedRel;
                d.SortOrder = 9000 + static_cast<int32_t>(rank);
            } else if (rank < 278u) {
                d.MaterialPath = matGreenRel;
                d.Opacity = 0.0f;
                d.SortOrder = 10 + static_cast<int32_t>(rank - 248u);
            } else if (rank == 279u) {
                d.MaterialPath = matGreenRel;
                d.Opacity = 1.0f;
                d.SortOrder = 100;
            } else { // rank == 278u
                d.MaterialPath = matBlueRel;
                d.Opacity = 1.0f;
                d.SortOrder = 200;
            }
            world.Decals[dstIdx] = std::move(d);
        }

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubG_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubG_Depth")),
                       "SubG target init failed");

        PerspectiveCamera cam(56.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeSettings = [](bool bindlessOn, bool decalsOn) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            s.EnableBindlessMaterials = bindlessOn;
            s.EnableDecals = decalsOn;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnableToneMapping = false;
            s.EnableSkybox = false;
            s.EnableShadows = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            return s;
        };

        auto vt = BuildTargetsForSettings(device, makeSettings(true, true), W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubG ViewTargets failed");

        for (int frame = 0; frame < 2; ++frame) {
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeSettings(true, true), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubG overflow render failed");
        }

        std::vector<uint32_t> tileCounts, tileIndices;
        DecalOverflowTelemetry tileTele{};
        uint32_t tilesX = 0u, tilesY = 0u;
        M24_DBUF_CHECK(renderer.ReadbackLastDecalTileCullForTest(tileCounts, tileIndices, tileTele, &tilesX, &tilesY),
                       "SubG tile cull readback failed");

        const auto& diagTele = renderer.GetDiagnostics().GetFrame().DecalTelemetry;
        M24_DBUF_CHECK(tileTele.ActiveViewDecals == kMaxDecalsPerView && tileTele.OmittedViewDecals == 24u &&
                       tileTele.TileOverflowCount > 0u && tileTele.MaxTileDecalOccupancy == kMaxDecalsPerTile &&
                       diagTele.OmittedViewDecalCount == 24u && diagTele.TileOverflowCount > 0u &&
                       diagTele.MaxTileOccupancy == kMaxDecalsPerTile,
                       "SubG overflow telemetry mismatch: active=" + std::to_string(tileTele.ActiveViewDecals) +
                       ", omittedView=" + std::to_string(tileTele.OmittedViewDecals) +
                       ", tileOverflow=" + std::to_string(tileTele.TileOverflowCount) +
                       ", maxTile=" + std::to_string(tileTele.MaxTileDecalOccupancy));

        uint32_t cx = 0u, cy = 0u;
        M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { 0.0f, 0.0f, -4.0f }, cx, cy), "SubG center project failed");
        const uint32_t centerTile = (cy / kDecalTileSizePx) * tilesX + (cx / kDecalTileSizePx);
        M24_DBUF_CHECK(tileCounts[centerTile] == kMaxDecalsPerTile,
                       "SubG center tile count expected 32, got " + std::to_string(tileCounts[centerTile]));
        // Tile list in g_DecalVolumes ascending-priority space: top-32 are indices [224..255] (= rank 248..279);
        // sorted by ascending SortOrder, last two elements MUST be index 255 (rank 279, SortOrder 100) then index 254 (rank 278, SortOrder 200)!
        const uint32_t tileBase = centerTile * kMaxDecalsPerTile;
        for (uint32_t k = 0u; k < 30u; ++k) {
            M24_DBUF_CHECK(tileIndices[tileBase + k] == 224u + k,
                           "SubG tile index order mismatch at slot " + std::to_string(k) +
                           ": got " + std::to_string(tileIndices[tileBase + k]));
        }
        M24_DBUF_CHECK(tileIndices[tileBase + 30u] == 255u && tileIndices[tileBase + 31u] == 254u,
                       "SubG expected top-priority decals in ascending SortOrder at slots 30/31");

        const auto dbBase = ReadbackRGBA16F(*renderer.GetLastDecalDBufferBaseColorTexture(), renderer.GetLastDecalDBufferResourceLayout());
        const size_t centerIdx = static_cast<size_t>(cy) * W + cx;
        // Blue(0,0,1,a=0.5) composited over Green(0,1,0,a=1.0) -> (0.0, 0.5, 0.5, 1.0), NOT red!
        M24_DBUF_CHECK(std::abs(dbBase[centerIdx].r - 0.0f) < 0.01f &&
                       std::abs(dbBase[centerIdx].g - 0.5f) < 0.02f &&
                       std::abs(dbBase[centerIdx].b - 0.5f) < 0.02f &&
                       std::abs(dbBase[centerIdx].a - 1.0f) < 0.01f,
                       "SubG overflow composited color mismatch (red leak or wrong SortOrder)");
        // Corner pixel outside wall & outside decals stays untouched
        M24_DBUF_CHECK(dbBase[static_cast<size_t>(2u) * W + 2u] == glm::vec4(0.0f),
                       "SubG border pixel out-of-bounds write detected");

        // BindlessTier == 0 policy fallback -> FallbackBaseSurface + parity with decals=false
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeSettings(true, false), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubG ref decals=false failed");
        const auto baseNoDecalImg = ReadbackRGBA8(colorTex);

        renderer.SetSimulateBindlessTierZeroForTest(true);
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeSettings(true, true), nullptr, vt);
        const bool tier0RenderOk = renderer.WasLastRenderSuccessful() && device.WaitIdle();
        renderer.SetSimulateBindlessTierZeroForTest(false);
        M24_DBUF_CHECK(tier0RenderOk, "SubG FallbackBaseSurface render failed");
        const auto routeNoBindless = renderer.GetLastEffectiveViewRoute();
        M24_DBUF_CHECK(routeNoBindless.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface &&
                       routeNoBindless.DecalRouteReason == "decal_requires_bindless_space9_tier1" &&
                       renderer.GetLastStage1ReceiverNormalTexture() == nullptr,
                       "SubG expected FallbackBaseSurface reason decal_requires_bindless_space9_tier1, got " +
                       routeNoBindless.DecalRouteReason);
        const auto fbImg = ReadbackRGBA8(colorTex);
        const float fbDiff = MeanRGBDiff(fbImg, baseNoDecalImg);
        M24_DBUF_CHECK(fbDiff < 1e-4f, "SubG FallbackBaseSurface base-surface parity mismatch: diff=" + std::to_string(fbDiff));

        std::cout << "  PASS SubtestG Overflow (>32/tile & >256/view) + FallbackBaseSurface Parity" << std::endl;
        return true;
    }

    bool RunSubtestH_ShadedMultiRouteParityNormalBlendAndCutout(RHIType backend,
                                                                RHIDevice& device,
                                                                RHISceneRenderer& renderer,
                                                                const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string tgaCutRel = "m24_decal_buffer_temp/m24_subH_cutout_" + tag + ".tga";
        const std::string nrmFlatRel = "m24_decal_buffer_temp/m24_subH_nrm_flat_" + tag + ".tga";
        const std::string nrmTiltRel = "m24_decal_buffer_temp/m24_subH_nrm_tilt_" + tag + ".tga";
        const std::string mgCutRel = "m24_decal_buffer_temp/m24_subH_cutout_" + tag + ".kiteasset";
        const std::string mgOpqRel = "m24_decal_buffer_temp/m24_subH_opaque_mg_" + tag + ".kiteasset";
        const std::string decRnmRel = "m24_decal_buffer_temp/m24_subH_dec_rnm_" + tag + ".kiteasset";
        const std::string decTiltRel = "m24_decal_buffer_temp/m24_subH_dec_tilt_" + tag + ".kiteasset";
        const std::string decFgRel = "m24_decal_buffer_temp/m24_subH_dec_fg_" + tag + ".kiteasset";
        const std::string decBgRel = "m24_decal_buffer_temp/m24_subH_dec_bg_" + tag + ".kiteasset";
        const std::string decMgRel = "m24_decal_buffer_temp/m24_subH_dec_mg_" + tag + ".kiteasset";
        const std::string decSkelRel = "m24_decal_buffer_temp/m24_subH_dec_skel_" + tag + ".kiteasset";

        auto writeUniformTGA = [&](const std::string& rel, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            return WriteCustomTGA(tempDir / std::filesystem::path(rel).filename(), 4u, 4u,
                [&](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> { return { r, g, b, a }; });
        };
        auto writeDecalAsset = [&](const std::string& rel, float r, float g, float b, float a,
                                   float rough, float metal, const std::string& nrmPath) {
            std::string s = "MaterialAsset:\n  SurfaceType: Opaque\n";
            s += "  AlbedoColor: [" + std::to_string(r) + ", " + std::to_string(g) + ", " +
                 std::to_string(b) + ", " + std::to_string(a) + "]\n";
            s += "  Roughness: " + std::to_string(rough) + "\n";
            s += "  Metallic: " + std::to_string(metal) + "\n";
            s += "  NormalStrength: 1.0\n";
            if (!nrmPath.empty()) s += "  NormalMap: " + nrmPath + "\n";
            return WriteTextFile(tempDir / std::filesystem::path(rel).filename(), s);
        };

        M24_DBUF_CHECK(WriteSplitAlphaTGA(tempDir / std::filesystem::path(tgaCutRel).filename()) &&
                       writeUniformTGA(nrmFlatRel, 128u, 128u, 255u, 255u) &&
                       writeUniformTGA(nrmTiltRel, 80u, 128u, 235u, 255u) &&
                       writeDecalAsset(decRnmRel, 0.52f, 0.10f, 0.08f, 1.0f, 0.75f, 0.0f, nrmFlatRel) &&
                       writeDecalAsset(decTiltRel, 0.15f, 0.38f, 0.94f, 0.90f, 0.25f, 0.0f, nrmTiltRel) &&
                       writeDecalAsset(decFgRel, 0.94f, 0.01f, 0.01f, 1.0f, 0.40f, 0.0f, "") &&
                       writeDecalAsset(decBgRel, 0.01f, 0.12f, 0.94f, 1.0f, 0.40f, 0.0f, "") &&
                       writeDecalAsset(decMgRel, 0.92f, 0.15f, 0.92f, 1.0f, 0.35f, 0.0f, nrmTiltRel) &&
                       writeDecalAsset(decSkelRel, 0.12f, 0.92f, 0.20f, 1.0f, 0.35f, 0.0f, nrmTiltRel),
                       "SubH decal assets write failed");

        MaterialGraphDiagnostic mgDiag{};
        M24_DBUF_CHECK(MaterialGraph::Save(tempDir / std::filesystem::path(mgCutRel).filename(),
                                           MakeCutoutTexturedGraphDoc("SubHCut_" + tag, 924201ull, tgaCutRel), &mgDiag) &&
                       MaterialGraph::Save(tempDir / std::filesystem::path(mgOpqRel).filename(),
                                           MakeBindlessOpaqueGraphDoc("SubHOpq_" + tag, 924202ull), &mgDiag),
                       "SubH MaterialGraph save failed: " + mgDiag.Code + ": " + mgDiag.Message);

        auto* arena = renderer.GetGeometryArena();
        M24_DBUF_CHECK(arena && arena->IsValid(), "SubH arena invalid");
        CDAGAdmittedMesh cdagNrm{}, cdagFlat{};
        M24_DBUF_CHECK(CreateCDAGSurfaceMesh(arena, 924211ull, "M24_SubH_CDAG_Nrm", 6, 0.48f, 0.48f, 0.0f, cdagNrm) &&
                       CreateCDAGSurfaceMesh(arena, 924212ull, "M24_SubH_CDAG_Flat", 6, 0.46f, 0.46f, 0.0f, cdagFlat),
                       "SubH CDAG panel build failed");

        auto makeQuad = [&](float hw, float hh, const std::string& name) {
            return RHIMesh::CreateFromRaw(
                { { -hw, -hh, 0.0f }, { hw, -hh, 0.0f }, { hw, hh, 0.0f }, { -hw, hh, 0.0f } },
                { 0u, 1u, 2u, 0u, 2u, 3u },
                std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
                { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
                glm::vec4(1.0f), name);
        };
        auto cutoutQuad = makeQuad(0.45f, 0.45f, "M24_SubH_CutoutQuad");
        auto backQuad = makeQuad(0.75f, 0.75f, "M24_SubH_BackQuad");
        auto mgQuad = makeQuad(0.45f, 0.45f, "M24_SubH_MGQuad");
        auto skel = MakeSkinnedCube(0.60f);
        M24_DBUF_CHECK(cutoutQuad && cutoutQuad->IsValid() && backQuad && backQuad->IsValid() &&
                       mgQuad && mgQuad->IsValid() && skel && skel->IsValid(),
                       "SubH quad/skinned mesh invalid");

        // Receiver tangent-space normal tilted strongly toward +X so RNM vs LinearBlend separates cleanly under +X light
        RHITexture recvTiltTex;
        {
            auto desc = RHITextureDesc::RenderTarget2D(4u, 4u, RHITextureFormat::RGBA8_UNORM, "SubH_RecvTiltNrm");
            desc.Usage = RHITextureUsage::ShaderResource;
            M24_DBUF_CHECK(recvTiltTex.Init(desc), "SubH recvTiltTex init failed");
            std::vector<uint8_t> bytes(4u * 4u * 4u);
            for (size_t i = 0u; i < 16u; ++i) {
                bytes[i * 4u + 0u] = 230u; // +0.80 tangent X
                bytes[i * 4u + 1u] = 128u;
                bytes[i * 4u + 2u] = 205u; // +0.60 tangent Z
                bytes[i * 4u + 3u] = 255u;
            }
            nri::TextureSubresourceUploadDesc sub{ bytes.data(), 1u, 4u * 4u, 16u * 4u };
            nri::TextureUploadDesc up{};
            up.texture = recvTiltTex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
            M24_DBUF_CHECK(device.UploadData(&up, 1, nullptr, 0) == nri::Result::SUCCESS, "SubH recvTiltTex upload failed");
        }
        auto recvTiltPtr = std::shared_ptr<RHITexture>(&recvTiltTex, [](RHITexture*) {});

        RHIMaterialDesc mdNrm{};
        mdNrm.ShadingModel = RHIShadingModel::TexturedPBR;
        mdNrm.SurfaceType = SurfaceType::Opaque;
        mdNrm.BaseColor = { 0.10f, 0.10f, 0.10f, 1.0f };
        mdNrm.Roughness = 0.25f;
        auto matNrmRecv = std::make_shared<RHIMaterial>(mdNrm);
        matNrmRecv->SetTexture(RHITextureSlot::Normal, recvTiltPtr);

        RHIMaterialDesc mdFlat{};
        mdFlat.ShadingModel = RHIShadingModel::SolidColor;
        mdFlat.SurfaceType = SurfaceType::Opaque;
        mdFlat.BaseColor = { 0.10f, 0.10f, 0.11f, 1.0f };
        mdFlat.Roughness = 0.65f;
        auto matFlatRecv = std::make_shared<RHIMaterial>(mdFlat);

        RenderWorld world{};
        world.SceneRevision = 20u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.65f, 0.22f, 0.72f));
        world.DirectionalLight->Intensity = 0.95f;
        world.DirectionalLight->AmbientIntensity = 0.14f;
        world.DirectionalLight->CastsShadows = false;

        auto pushMesh = [&](uint32_t id, const std::shared_ptr<RHIMesh>& mesh, glm::vec3 pos,
                            const std::shared_ptr<RHIMaterial>& mat, glm::vec4 albedo, uint32_t mask) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = id;
            inst.NativeMesh = mesh;
            inst.NativeView = mesh->CaptureView();
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
            inst.Material.RHIMaterialAsset = mat;
            inst.Material.AlbedoColor = albedo;
            inst.DecalReceiverMask = mask;
            inst.CastsShadows = false;
            world.Meshes.push_back(std::move(inst));
        };

        // Col 1 (-2.05): Normal-mapped CDAG panel (RNM vs LinearBlend target)
        pushMesh(2001u, cdagNrm.Mesh, { -2.05f, 0.0f, -4.0f }, matNrmRecv, mdNrm.BaseColor, 0x01u);
        // Col 2 (-0.95): Flat CDAG panel receiving tilted-normal blue decal
        pushMesh(2002u, cdagFlat.Mesh, { -0.95f, 0.0f, -4.0f }, matFlatRecv, mdFlat.BaseColor, 0x02u);

        // Col 3 (+0.15): Cutout MaterialGraph (top half alpha=1 mask=0x04, bottom half discarded -> background wall mask=0x08)
        RenderMeshInstance cutInst{};
        cutInst.EntityID = 2003u;
        cutInst.StableUUID = 2003u;
        cutInst.NativeMesh = cutoutQuad;
        cutInst.NativeView = cutoutQuad->CaptureView();
        cutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.15f, 0.0f, -4.0f });
        cutInst.Material.UseMaterialGraph = true;
        cutInst.Material.MaterialPath = mgCutRel;
        cutInst.DecalReceiverMask = 0x04u;
        cutInst.CastsShadows = false;
        world.Meshes.push_back(std::move(cutInst));
        pushMesh(2004u, backQuad, { 0.15f, 0.0f, -5.2f }, matFlatRecv, mdFlat.BaseColor, 0x08u);

        // Col 4 (+1.20): Opaque MaterialGraph panel (works with both Bindless=true & Bindless=false + GTAO+SSR!)
        RenderMeshInstance mgInst{};
        mgInst.EntityID = 2005u;
        mgInst.StableUUID = 2005u;
        mgInst.NativeMesh = mgQuad;
        mgInst.NativeView = mgQuad->CaptureView();
        mgInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.20f, 0.0f, -4.0f });
        mgInst.Material.UseMaterialGraph = true;
        mgInst.Material.MaterialPath = mgOpqRel;
        mgInst.DecalReceiverMask = 0x10u;
        mgInst.CastsShadows = false;
        world.Meshes.push_back(std::move(mgInst));

        // Col 5 (+2.20): Skeletal space6 cube
        RenderSkinInstance skinInst{};
        skinInst.EntityID = 2006u;
        skinInst.StableUUID = 2006u;
        skinInst.NativeMesh = skel;
        skinInst.NativeView = skel->CaptureView();
        skinInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 2.20f, 0.0f, -4.0f });
        skinInst.WorldBoundsMin = glm::vec3(2.20f, 0.0f, -4.0f) - glm::vec3(0.4f);
        skinInst.WorldBoundsMax = glm::vec3(2.20f, 0.0f, -4.0f) + glm::vec3(0.4f);
        skinInst.HasValidBounds = true;
        skinInst.DecalReceiverMask = 0x20u;
        skinInst.CastsShadows = false;
        RenderPackedBoneMatrix3x4 idMat{};
        skinInst.CurrPalette = { idMat };
        skinInst.PrevPalette = { idMat };
        RenderMaterialData skinMat{};
        skinMat.RHIMaterialAsset = matFlatRecv;
        skinMat.AlbedoColor = mdFlat.BaseColor;
        skinInst.SubmeshMaterials = { skinMat };
        world.Skins.push_back(std::move(skinInst));

        auto makeDec = [&](uint32_t id, glm::vec3 c, glm::vec3 ext, const std::string& mp,
                           uint32_t mask, DecalNormalBlendMode nb) {
            RenderDecalVolume d = MakeWorldDecal(id, c, ext);
            d.MaterialPath = mp;
            d.LayerMask = mask;
            d.NormalBlendMode = nb;
            d.AngleFadeStart = 0.0f;
            d.AngleFadeEnd = 0.0f;
            return d;
        };
        world.Decals = {
            makeDec(2101u, { -2.05f, 0.0f, -4.0f }, { 0.90f, 0.90f, 0.6f }, decRnmRel,  0x01u, DecalNormalBlendMode::ReorientedNormalMapping),
            makeDec(2102u, { -0.95f, 0.0f, -4.0f }, { 0.85f, 0.85f, 0.6f }, decTiltRel, 0x02u, DecalNormalBlendMode::ReorientedNormalMapping),
            makeDec(2103u, {  0.15f, 0.0f, -4.0f }, { 0.85f, 0.85f, 0.6f }, decFgRel,   0x04u, DecalNormalBlendMode::ReorientedNormalMapping),
            makeDec(2104u, {  0.15f, 0.0f, -5.2f }, { 1.40f, 1.40f, 0.6f }, decBgRel,   0x08u, DecalNormalBlendMode::ReorientedNormalMapping),
            makeDec(2105u, {  1.20f, 0.0f, -4.0f }, { 0.85f, 0.85f, 0.6f }, decMgRel,   0x10u, DecalNormalBlendMode::ReorientedNormalMapping),
            makeDec(2106u, {  2.20f, 0.0f, -4.0f }, { 0.95f, 0.95f, 1.6f }, decSkelRel, 0x20u, DecalNormalBlendMode::ReorientedNormalMapping)
        };

        constexpr uint32_t W = 320u;
        constexpr uint32_t H = 160u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubH_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubH_Depth")),
                       "SubH target init failed");

        PerspectiveCamera cam(40.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeSettings = [&](GeometryVisibilityMode geomMode, bool decalsOn, bool bindlessMat) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = geomMode;
            s.EnableBindlessMaterials = bindlessMat;
            s.EnableDecals = decalsOn;
            s.EnableGTAO = true;
            s.EnableSSR = true;
            s.EnableToneMapping = false;
            s.EnableSkybox = false;
            s.EnableShadows = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            s.ClearColor = { 0.04f, 0.04f, 0.05f, 1.0f };
            return s;
        };

        auto vt = BuildTargetsForSettings(device, makeSettings(GeometryVisibilityMode::VisibilityIndexed, true, true),
                                          W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubH ViewTargets failed");

        auto idxAt = [&](const glm::vec3& wp) -> size_t {
            uint32_t px = 0u, py = 0u;
            ProjectWorldPoint(cam, W, H, wp, px, py);
            return static_cast<size_t>(py) * W + px;
        };
        const size_t nrmIdx     = idxAt({ -2.05f,  0.0f, -4.0f });
        const size_t flatIdx    = idxAt({ -0.95f,  0.0f, -4.0f });
        const size_t cutTopIdx  = idxAt({  0.15f,  0.22f, -4.0f });
        const size_t cutHoleIdx = idxAt({  0.15f, -0.22f, -5.2f });
        const size_t mgIdx      = idxAt({  1.20f,  0.0f, -4.0f });
        const size_t skelIdx    = idxAt({  2.20f,  0.0f, -3.40f });

        // 0. Reference without decals (CPUForward)
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, false, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH decals=false ref failed");
        const auto noDecalImg = ReadbackRGBA8(colorTex);

        // 1. CPUForward + RNM (Bindless=true)
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, true, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH CPUForward RNM failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                       "SubH expected NativeDBuffer");
        const auto fwdRnmImg = ReadbackRGBA8(colorTex);
        const auto fwdRnmPostNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

        const float meanDiff = MeanRGBDiff(fwdRnmImg, noDecalImg);
        M24_DBUF_CHECK(meanDiff > 0.025f &&
                       fwdRnmImg[nrmIdx].r > noDecalImg[nrmIdx].r + 0.15f &&
                       fwdRnmImg[flatIdx].b > noDecalImg[flatIdx].b + 0.10f &&
                       fwdRnmImg[cutTopIdx].r > noDecalImg[cutTopIdx].r + 0.20f &&
                       fwdRnmImg[cutHoleIdx].b > noDecalImg[cutHoleIdx].b + 0.20f &&
                       fwdRnmImg[mgIdx].r > noDecalImg[mgIdx].r + 0.15f &&
                       fwdRnmImg[skelIdx].g > noDecalImg[skelIdx].g + 0.15f,
                       "SubH expected all 6 receiver surfaces to visibly receive decals (meanDiff=" + std::to_string(meanDiff) +
                       ", nrmR=" + std::to_string(noDecalImg[nrmIdx].r) + "->" + std::to_string(fwdRnmImg[nrmIdx].r) +
                       ", flatB=" + std::to_string(noDecalImg[flatIdx].b) + "->" + std::to_string(fwdRnmImg[flatIdx].b) +
                       ", cutTopR=" + std::to_string(noDecalImg[cutTopIdx].r) + "->" + std::to_string(fwdRnmImg[cutTopIdx].r) +
                       ", cutHoleB=" + std::to_string(noDecalImg[cutHoleIdx].b) + "->" + std::to_string(fwdRnmImg[cutHoleIdx].b) +
                       ", mgR=" + std::to_string(noDecalImg[mgIdx].r) + "->" + std::to_string(fwdRnmImg[mgIdx].r) +
                       ", skelG=" + std::to_string(noDecalImg[skelIdx].g) + "->" + std::to_string(fwdRnmImg[skelIdx].g) + ")");

        // Verify cutout strictly accepts foreground red decal (0x04) on alpha=1 and background blue decal (0x08) on discarded half
        M24_DBUF_CHECK(fwdRnmImg[cutTopIdx].r > fwdRnmImg[cutTopIdx].b + 0.35f &&
                       fwdRnmImg[cutHoleIdx].b > fwdRnmImg[cutHoleIdx].r + 0.35f,
                       "SubH cutout alpha boundary cross-bleed between foreground & background decals (top=(" +
                       std::to_string(fwdRnmImg[cutTopIdx].r) + "," + std::to_string(fwdRnmImg[cutTopIdx].g) + "," + std::to_string(fwdRnmImg[cutTopIdx].b) +
                       "), hole=(" + std::to_string(fwdRnmImg[cutHoleIdx].r) + "," + std::to_string(fwdRnmImg[cutHoleIdx].g) + "," + std::to_string(fwdRnmImg[cutHoleIdx].b) + "))");

        // Verify post-decal m_OpaqueSceneNormal updated for MaterialGraph (with GTAO ON!), Flat CDAG, and Skeletal space6
        M24_DBUF_CHECK(fwdRnmPostNrm[nrmIdx].x > 0.30f &&
                       fwdRnmPostNrm[flatIdx].x < -0.25f &&
                       fwdRnmPostNrm[mgIdx].x < -0.25f &&
                       fwdRnmPostNrm[skelIdx].x < -0.25f,
                       "SubH post-decal m_OpaqueSceneNormal mismatch across RNM / Flat / MaterialGraph+GTAO / Skeletal");

        // 2. Fixed MaterialGraph (EnableBindlessMaterials=false -> MaterialGraph fixed descriptors still apply decals under CPUForward)
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, true, false), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH Fixed MaterialGraph failed");
        const auto fwdFixedImg = ReadbackRGBA8(colorTex);
        const float diffFixed = MeanRGBDiff(fwdFixedImg, fwdRnmImg);
        M24_DBUF_CHECK(diffFixed < 0.025f, "SubH Fixed vs Bindless CPUForward shaded parity mismatch: " + std::to_string(diffFixed));

        // 3. GPUIndirectLOD parity vs CPUForward
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::GPUIndirectLOD, true, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH GPUIndirectLOD failed");
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD,
                       "SubH expected GPUCulledIndexedIndirectLOD route");
        const auto indImg = ReadbackRGBA8(colorTex);
        const float diffInd = MeanRGBDiff(indImg, fwdRnmImg);
        M24_DBUF_CHECK(diffInd < 0.025f, "SubH GPUIndirectLOD vs CPUForward shaded parity mismatch: " + std::to_string(diffInd));

        // 4. VisibilityIndexed (2 frames for TwoPhaseHiZ + Resolve + Generic/Wave/Binned) parity vs CPUForward
        for (int f = 0; f < 2; ++f) {
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                     makeSettings(GeometryVisibilityMode::VisibilityIndexed, true, true), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH VisibilityIndexed failed");
        }
        M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                       "SubH expected VisibilityIndexedIndirect route");
        const auto visIdxImg = ReadbackRGBA8(colorTex);
        const auto visRnmPostNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);
        const float diffVisIdx = MeanRGBDiff(visIdxImg, fwdRnmImg);
        M24_DBUF_CHECK(diffVisIdx < 0.025f &&
                       visRnmPostNrm[nrmIdx].x > 0.30f && visRnmPostNrm[flatIdx].x < -0.25f,
                       "SubH VisibilityIndexed vs CPUForward shaded/normal parity mismatch: " + std::to_string(diffVisIdx));

        // 5. VisibilityMeshShader (VisibilityTaskMesh on supported GPUs, 2 frames) parity vs CPUForward
        for (int f = 0; f < 2; ++f) {
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                     makeSettings(GeometryVisibilityMode::VisibilityMeshShader, true, true), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH VisibilityMeshShader failed");
        }
        if (device.GetCapabilities().IsMeshShaderSupported && device.GetCapabilities().SupportsMeshShaderInterface) {
            M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh,
                           "SubH expected VisibilityTaskMesh route on mesh-shader GPU");
        }
        const auto visMeshImg = ReadbackRGBA8(colorTex);
        const float diffVisMesh = MeanRGBDiff(visMeshImg, fwdRnmImg);
        M24_DBUF_CHECK(diffVisMesh < 0.025f, "SubH VisibilityMeshShader vs CPUForward shaded parity mismatch: " + std::to_string(diffVisMesh));

        // 6. LinearBlend vs ReorientedNormalMapping on BOTH CPUForward and VisibilityIndexed
        world.Decals[0].NormalBlendMode = DecalNormalBlendMode::LinearBlend;
        ++world.SceneRevision;

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::CPUForward, true, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH CPUForward LinearBlend failed");
        const auto fwdLinImg = ReadbackRGBA8(colorTex);
        const auto fwdLinPostNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex,
                                 makeSettings(GeometryVisibilityMode::VisibilityIndexed, true, true), nullptr, vt);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubH VisibilityIndexed LinearBlend failed");
        const auto visLinImg = ReadbackRGBA8(colorTex);
        const auto visLinPostNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

        // LinearBlend flattens tilted receiver normal toward decal's flat (0,0,1), shifting shaded irradiance measurably
        const float diffLinRoutes = MeanRGBDiff(fwdLinImg, visLinImg);
        M24_DBUF_CHECK(std::abs(fwdLinPostNrm[nrmIdx].x) < 0.08f && fwdLinPostNrm[nrmIdx].z > 0.95f &&
                       std::abs(visLinPostNrm[nrmIdx].x) < 0.08f && visLinPostNrm[nrmIdx].z > 0.95f &&
                       fwdRnmImg[nrmIdx].r > fwdLinImg[nrmIdx].r + 0.03f &&
                       visIdxImg[nrmIdx].r > visLinImg[nrmIdx].r + 0.03f &&
                       diffLinRoutes < 0.025f,
                       "SubH LinearBlend flattening vs RNM failed (fwdRnmR=" + std::to_string(fwdRnmImg[nrmIdx].r) +
                       ", fwdLinR=" + std::to_string(fwdLinImg[nrmIdx].r) +
                       ", visRnmR=" + std::to_string(visIdxImg[nrmIdx].r) +
                       ", visLinR=" + std::to_string(visLinImg[nrmIdx].r) +
                       ", linNrmX=" + std::to_string(fwdLinPostNrm[nrmIdx].x) +
                       ", diffLinRoutes=" + std::to_string(diffLinRoutes) + ")");

        std::cout << "  PASS SubtestH Shaded Multi-Route Parity + RNM vs LinearBlend + Cutout + MaterialGraph + Skeletal (diffInd="
                  << diffInd << ", diffVisIdx=" << diffVisIdx << ", diffVisMesh=" << diffVisMesh << ")\n";
        return true;
    }

    bool RunSubtestI_PostDecalReflectionsAndPreservation(RHIType backend,
                                                         RHIDevice& device,
                                                         RHISceneRenderer& renderer,
                                                         const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string nrmSSRTiltRel = "m24_decal_buffer_temp/m24_subI_ssr_tilt_" + tag + ".tga";
        const std::string nrmVelTiltRel = "m24_decal_buffer_temp/m24_subI_vel_tilt_" + tag + ".tga";
        const std::string decSSRRel     = "m24_decal_buffer_temp/m24_subI_dec_ssr_" + tag + ".kiteasset";
        const std::string decPlanarRel  = "m24_decal_buffer_temp/m24_subI_dec_planar_" + tag + ".kiteasset";
        const std::string tgaCutRel     = "m24_decal_buffer_temp/m24_subI_cutout_" + tag + ".tga";
        const std::string mgCutRel      = "m24_decal_buffer_temp/m24_subI_cutout_" + tag + ".kiteasset";
        const std::string decVelRel     = "m24_decal_buffer_temp/m24_subI_dec_vel_" + tag + ".kiteasset";

        auto writeUniformTGA = [&](const std::string& rel, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            return WriteCustomTGA(tempDir / std::filesystem::path(rel).filename(), 4u, 4u,
                [&](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> { return { r, g, b, a }; });
        };
        auto writeDecalAsset = [&](const std::string& rel, float r, float g, float b, float a,
                                   float rough, float metal, const std::string& nrmPath) {
            std::string s = "MaterialAsset:\n  SurfaceType: Opaque\n";
            s += "  AlbedoColor: [" + std::to_string(r) + ", " + std::to_string(g) + ", " +
                 std::to_string(b) + ", " + std::to_string(a) + "]\n";
            s += "  Roughness: " + std::to_string(rough) + "\n";
            s += "  Metallic: " + std::to_string(metal) + "\n";
            s += "  NormalStrength: 1.0\n";
            if (!nrmPath.empty()) s += "  NormalMap: " + nrmPath + "\n";
            return WriteTextFile(tempDir / std::filesystem::path(rel).filename(), s);
        };

        // Mild +X normal tilt (163, 128, 250 -> ~(0.28, 0, 0.96)) deflects grazing SSR ray outward into +X,+Z (never behind mirror plane!)
        // Strong +X normal tilt (232, 128, 175 -> ~(0.86, 0, 0.50)) for Planar & Velocity preservation tests
        M24_DBUF_CHECK(writeUniformTGA(nrmSSRTiltRel, 163u, 128u, 250u, 255u) &&
                       writeUniformTGA(nrmVelTiltRel, 232u, 128u, 175u, 255u) &&
                       WriteSplitAlphaTGA(tempDir / std::filesystem::path(tgaCutRel).filename()) &&
                       writeDecalAsset(decSSRRel, 0.95f, 0.95f, 0.95f, 1.0f, 0.04f, 1.0f, nrmSSRTiltRel) &&
                       writeDecalAsset(decPlanarRel, 0.95f, 0.95f, 0.95f, 1.0f, 0.04f, 1.0f, nrmVelTiltRel) &&
                       writeDecalAsset(decVelRel, 0.95f, 0.25f, 0.15f, 1.0f, 0.25f, 0.1f, nrmVelTiltRel),
                       "SubI asset writes failed");
        MaterialGraphDiagnostic mgDiag{};
        M24_DBUF_CHECK(MaterialGraph::Save(tempDir / std::filesystem::path(mgCutRel).filename(),
                                           MakeCutoutTexturedGraphDoc("SubICut_" + tag, 924301ull, tgaCutRel), &mgDiag),
                       "SubI cutout graph save failed");

        auto* arena = renderer.GetGeometryArena();
        CDAGAdmittedMesh mirrorCDAG{};
        M24_DBUF_CHECK(CreateCDAGSurfaceMesh(arena, 924311ull, "M24_SubI_Mirror", 6, 0.80f, 0.80f, 0.0f, mirrorCDAG),
                       "SubI mirror CDAG failed");
        auto boxMesh = RHIMesh::CreateCube(1.0f);
        auto skel = MakeSkinnedCube(0.65f);
        M24_DBUF_CHECK(boxMesh && boxMesh->IsValid() && skel && skel->IsValid(), "SubI box/skel mesh invalid");

        auto makeEmissive = [&](glm::vec3 em) {
            RHIMaterialDesc d{};
            d.ShadingModel = RHIShadingModel::SolidColor;
            d.SurfaceType = SurfaceType::Opaque;
            d.BaseColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            d.EmissiveColor = em;
            d.EmissiveIntensity = 1.0f;
            return std::make_shared<RHIMaterial>(d);
        };
        RHIMaterialDesc mdMirror{};
        mdMirror.ShadingModel = RHIShadingModel::MetallicRoughness;
        mdMirror.SurfaceType = SurfaceType::Opaque;
        mdMirror.BaseColor = { 0.95f, 0.95f, 0.95f, 1.0f };
        mdMirror.Roughness = 0.04f;
        mdMirror.Metallic = 1.0f;
        mdMirror.EnableEnvironmentReflections = true;
        auto matMirror = std::make_shared<RHIMaterial>(mdMirror);

        // Part 1: Post-decal m_OpaqueSceneNormal -> SSRPass on CPUForward & VisibilityIndexed
        {
            RenderWorld ssrWorld{};
            ssrWorld.SceneRevision = 30u;
            ssrWorld.DirectionalLight = RenderDirectionalLight{};
            ssrWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 0.2f, 0.98f));
            ssrWorld.DirectionalLight->Intensity = 0.25f;
            ssrWorld.DirectionalLight->AmbientIntensity = 0.02f;
            ssrWorld.DirectionalLight->CastsShadows = false;

            RenderMeshInstance mirrorInst{};
            mirrorInst.EntityID = 3001u;
            mirrorInst.StableUUID = 3001u;
            mirrorInst.NativeMesh = mirrorCDAG.Mesh;
            mirrorInst.NativeView = mirrorCDAG.Mesh->CaptureView();
            mirrorInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.0f });
            mirrorInst.Material.RHIMaterialAsset = matMirror;
            mirrorInst.Material.AlbedoColor = mdMirror.BaseColor;
            mirrorInst.Material.Roughness = 0.04f;
            mirrorInst.Material.Metallic = 1.0f;
            mirrorInst.DecalReceiverMask = 0x01u;
            mirrorInst.CastsShadows = false;
            ssrWorld.Meshes.push_back(mirrorInst);

            // Emissive GREEN target at (+1.85, 0, -3.0) in front of z=-4.0 plane:
            // From cam(-2.2, 0, 0), flat N=(0,0,1) reflects to x=+0.53 (misses!), tilted N=(0.28,0,0.96) reflects to (+1.85, 0, -3.0) (hits!)
            RenderMeshInstance greenTarget{};
            greenTarget.EntityID = 3002u;
            greenTarget.StableUUID = 3002u;
            greenTarget.NativeMesh = boxMesh;
            greenTarget.NativeView = boxMesh->CaptureView();
            greenTarget.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.85f, 0.0f, -3.0f }), { 1.1f, 2.8f, 0.9f });
            greenTarget.Material.RHIMaterialAsset = makeEmissive({ 0.0f, 12.0f, 0.0f });
            greenTarget.Material.AlbedoColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            greenTarget.DecalReceiverMask = 0u;
            greenTarget.CastsShadows = false;
            ssrWorld.Meshes.push_back(greenTarget);

            RenderDecalVolume ssrDecal = MakeWorldDecal(3101u, { 0.0f, 0.0f, -4.0f }, { 1.4f, 1.4f, 0.6f });
            ssrDecal.MaterialPath = decSSRRel;
            ssrDecal.ChannelMask = DecalChannelMask::All;
            ssrDecal.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
            ssrDecal.AngleFadeStart = 0.0f;
            ssrDecal.AngleFadeEnd = 0.0f;
            ssrWorld.Decals.push_back(ssrDecal);

            constexpr uint32_t W = 256u;
            constexpr uint32_t H = 160u;
            RHITexture colorTex, depthTex;
            M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubI_SSR_Color")) &&
                           depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubI_SSR_Depth")),
                           "SubI SSR target init failed");
            PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
            cam.SetViewMatrix(
                glm::lookAtRH(glm::vec3(-2.2f, 0.0f, 0.0f), glm::vec3(0.45f, 0.0f, -3.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(-2.2f, 0.0f, 0.0f));

            auto makeSSRSettings = [&](GeometryVisibilityMode mode, bool decalsOn) {
                SceneRenderSettings s{};
                s.GeometryRouteMode = mode;
                s.EnableBindlessMaterials = true;
                s.EnableDecals = decalsOn;
                s.EnableGTAO = false;
                s.EnableSSR = true;
                s.SSRLengthPixels = 128.0f;
                s.SSRStrength = 1.0f;
                s.EnableToneMapping = false;
                s.EnableSkybox = false;
                s.EnableShadows = false;
                s.EnableParticles = false;
                s.EnableStudioLightLobes = false;
                s.ClearColor = { 0.01f, 0.01f, 0.01f, 1.0f };
                return s;
            };

            auto vt = BuildTargetsForSettings(device, makeSSRSettings(GeometryVisibilityMode::CPUForward, true),
                                              W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vt != nullptr, "SubI SSR ViewTargets failed");

            uint32_t mx = 0u, my = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { 0.0f, 0.0f, -4.0f }, mx, my), "SubI mirror project fail");
            const size_t mirrorIdx = static_cast<size_t>(my) * W + mx;

            renderer.RenderWorldView(ssrWorld, cam, &colorTex, &depthTex,
                                     makeSSRSettings(GeometryVisibilityMode::CPUForward, false), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI SSR decals=false failed");
            const auto noDecImg = ReadbackRGBA8(colorTex);

            renderer.RenderWorldView(ssrWorld, cam, &colorTex, &depthTex,
                                     makeSSRSettings(GeometryVisibilityMode::CPUForward, true), nullptr, vt);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI SSR CPUForward decals=true failed");
            const auto fwdSSRImg = ReadbackRGBA8(colorTex);
            const auto fwdSSRNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(ssrWorld, cam, &colorTex, &depthTex,
                                         makeSSRSettings(GeometryVisibilityMode::VisibilityIndexed, true), nullptr, vt);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI SSR VisibilityIndexed failed");
            }
            const auto visSSRImg = ReadbackRGBA8(colorTex);
            const auto visSSRNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

            M24_DBUF_CHECK(fwdSSRNrm[mirrorIdx].x > 0.20f && visSSRNrm[mirrorIdx].x > 0.20f &&
                           fwdSSRImg[mirrorIdx].g > noDecImg[mirrorIdx].g + 0.08f &&
                           visSSRImg[mirrorIdx].g > noDecImg[mirrorIdx].g + 0.08f &&
                           std::abs(fwdSSRImg[mirrorIdx].g - visSSRImg[mirrorIdx].g) < 0.08f,
                           "SubI SSR post-decal normal reflection check failed: fwdG=" + std::to_string(fwdSSRImg[mirrorIdx].g) +
                           " visG=" + std::to_string(visSSRImg[mirrorIdx].g) + " baseG=" + std::to_string(noDecImg[mirrorIdx].g) +
                           " fwdNrmX=" + std::to_string(fwdSSRNrm[mirrorIdx].x));
        }

        // Part 2: Post-decal m_OpaqueSceneNormal -> PlanarReflectionPass perturbation
        {
            renderer.ClearPlanarReflectionCaptures();
            RenderWorld planarWorld{};
            planarWorld.SceneRevision = 31u;
            planarWorld.Skybox.Authored = true;
            planarWorld.Skybox.Enabled = false;

            RenderPlanarReflector refl{};
            refl.EntityID = 3201u;
            refl.StableUUID = 9243201ull;
            refl.Position = { 0.0f, -0.7f, -4.2f };
            refl.Normal = { 0.0f, 1.0f, 0.0f };
            refl.Tangent = { 1.0f, 0.0f, 0.0f };
            refl.Bitangent = { 0.0f, 0.0f, 1.0f };
            refl.HalfExtents = { 3.5f, 3.5f };
            refl.EdgeFadeDistance = 0.25f;
            refl.MaxRoughness = 0.45f;
            refl.Intensity = 1.0f;
            refl.ResolutionScale = 0.5f;
            refl.CaptureShadows = false;
            refl.CaptureSkybox = false;
            refl.ClipToExtents = true;
            refl.CaptureMode = PlanarReflectionCaptureMode::Automatic;
            planarWorld.PlanarReflectors.push_back(refl);

            // Place top surface of floor box cleanly on y = refl.Position.y (planeDist == 0.0)
            RenderMeshInstance floorInst{};
            floorInst.EntityID = refl.EntityID;
            floorInst.StableUUID = refl.StableUUID;
            floorInst.NativeMesh = boxMesh;
            floorInst.NativeView = boxMesh->CaptureView();
            floorInst.WorldTransform = glm::scale(
                glm::translate(glm::mat4(1.0f), { refl.Position.x, refl.Position.y - 0.05f, refl.Position.z }),
                { 6.0f, 0.1f, 6.0f });
            floorInst.Material.RHIMaterialAsset = matMirror;
            floorInst.Material.AlbedoColor = mdMirror.BaseColor;
            floorInst.Material.Roughness = 0.04f;
            floorInst.Material.Metallic = 1.0f;
            floorInst.DecalReceiverMask = 0x01u;
            floorInst.CastsShadows = false;
            planarWorld.Meshes.push_back(floorInst);

            // Overhead bright GREEN emitter in planar reflection directly along reflected ray from (0,1.8,-0.2) via (0,-0.7,-4.2)
            RenderMeshInstance ovhGreen{};
            ovhGreen.EntityID = 3202u;
            ovhGreen.StableUUID = 3202u;
            ovhGreen.NativeMesh = boxMesh;
            ovhGreen.NativeView = boxMesh->CaptureView();
            ovhGreen.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 1.0f, -7.2f }), { 3.5f, 2.4f, 3.0f });
            ovhGreen.Material.RHIMaterialAsset = makeEmissive({ 0.0f, 8.0f, 0.0f });
            ovhGreen.Material.AlbedoColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            ovhGreen.CastsShadows = false;
            planarWorld.Meshes.push_back(ovhGreen);

            // Project tilted normal decal downward onto floor: rotate +90 deg X so -Z_local maps to +Y (cosTheta=1.0)
            RenderDecalVolume pDec{};
            pDec.EntityID = 3203u;
            pDec.StableUUID = 3203u;
            const glm::mat4 rotFloor = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), { 1.0f, 0.0f, 0.0f });
            pDec.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), refl.Position) * rotFloor, { 2.0f, 2.0f, 1.0f });
            pDec.WorldToLocal = glm::inverse(pDec.WorldTransform);
            pDec.BoundsCenter = refl.Position;
            pDec.BoundsRadius = 2.0f;
            pDec.MaterialPath = decPlanarRel;
            pDec.ChannelMask = DecalChannelMask::Normal | DecalChannelMask::Roughness;
            pDec.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
            pDec.FadeDistance = 200.0f;
            pDec.FadeRange = 20.0f;
            pDec.AngleFadeStart = 0.0f;
            pDec.AngleFadeEnd = 0.0f;
            pDec.LayerMask = 0x01u;
            planarWorld.Decals.push_back(pDec);

            constexpr uint32_t W = 160u;
            constexpr uint32_t H = 128u;
            PerspectiveCamera cam(55.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
            cam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 1.8f, -0.2f), refl.Position, glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 1.8f, -0.2f));

            auto makePlanarSettings = [&](bool decalsOn) {
                SceneRenderSettings s{};
                s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                s.EnableBindlessMaterials = true;
                s.EnableDecals = decalsOn;
                s.EnablePlanarReflections = true;
                s.PlanarReflectionResolutionScale = 0.5f;
                s.EnableSSR = false;
                s.EnableToneMapping = false;
                s.EnableSkybox = false;
                s.EnableShadows = false;
                s.EnableParticles = false;
                s.EnableStudioLightLobes = false;
                s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
                return s;
            };

            RHITexture colorTex, depthTex;
            M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubI_Planar_Color")) &&
                           depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubI_Planar_Depth")),
                           "SubI planar color/depth failed");

            renderer.RenderWorldView(planarWorld, cam, &colorTex, &depthTex, makePlanarSettings(false));
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI planar decals=false failed");
            const auto planarNoDecImg = ReadbackRGBA8(colorTex);

            renderer.RenderWorldView(planarWorld, cam, &colorTex, &depthTex, makePlanarSettings(true));
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI planar decals=true failed");
            const auto planarDecImg = ReadbackRGBA8(colorTex);
            const auto planarDecNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

            uint32_t fx = 0u, fy = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, refl.Position, fx, fy), "SubI planar center project fail");
            const size_t floorIdx = static_cast<size_t>(fy) * W + fx;
            const float planarDiff = std::abs(planarDecImg[floorIdx].g - planarNoDecImg[floorIdx].g);
            M24_DBUF_CHECK(planarDecNrm[floorIdx].x > 0.40f &&
                           planarNoDecImg[floorIdx].g > 0.20f &&
                           planarDiff > 0.15f,
                           "SubI PlanarReflection post-decal normal distortion missing: nrmX=" + std::to_string(planarDecNrm[floorIdx].x) +
                           ", baseG=" + std::to_string(planarNoDecImg[floorIdx].g) +
                           ", decG=" + std::to_string(planarDecImg[floorIdx].g) +
                           ", diffG=" + std::to_string(planarDiff));
        }

        // Part 3: Preservation of SceneDepth, ObjectID picking, Stage1GeomNormal, and Velocity motion vectors
        {
            auto cutoutQuad = RHIMesh::CreateFromRaw(
                { { -0.45f, -0.45f, 0.0f }, { 0.45f, -0.45f, 0.0f }, { 0.45f, 0.45f, 0.0f }, { -0.45f, 0.45f, 0.0f } },
                { 0u, 1u, 2u, 0u, 2u, 3u },
                std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
                { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
                glm::vec4(1.0f), "M24_SubI_Cutout");
            auto backQuad = RHIMesh::CreateFromRaw(
                { { -0.75f, -0.75f, 0.0f }, { 0.75f, -0.75f, 0.0f }, { 0.75f, 0.75f, 0.0f }, { -0.75f, 0.75f, 0.0f } },
                { 0u, 1u, 2u, 0u, 2u, 3u },
                std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
                { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
                glm::vec4(1.0f), "M24_SubI_Back");
            M24_DBUF_CHECK(cutoutQuad && cutoutQuad->IsValid() && backQuad && backQuad->IsValid(), "SubI pres quads invalid");

            RHIMaterialDesc mdSolid{};
            mdSolid.ShadingModel = RHIShadingModel::SolidColor;
            mdSolid.SurfaceType = SurfaceType::Opaque;
            mdSolid.BaseColor = { 0.5f, 0.5f, 0.55f, 1.0f };
            auto matSolid = std::make_shared<RHIMaterial>(mdSolid);

            RenderWorld presWorld{};
            presWorld.SceneRevision = 32u;
            presWorld.DirectionalLight = RenderDirectionalLight{};
            presWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.3f, 0.4f, 0.85f));
            presWorld.DirectionalLight->Intensity = 1.5f;
            presWorld.DirectionalLight->AmbientIntensity = 0.25f;
            presWorld.DirectionalLight->CastsShadows = false;

            // Moving CDAG object on left (-1.35 prev frame -> -0.90 curr frame) to exercise non-zero Velocity
            const glm::mat4 prevMovTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -1.35f, 0.0f, -4.0f }), { 0.65f, 0.65f, 1.0f });
            const glm::mat4 currMovTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.90f, 0.0f, -4.0f }), { 0.65f, 0.65f, 1.0f });
            RenderMeshInstance movingInst{};
            movingInst.EntityID = 3301u;
            movingInst.StableUUID = 3301u;
            movingInst.NativeMesh = mirrorCDAG.Mesh;
            movingInst.NativeView = mirrorCDAG.Mesh->CaptureView();
            movingInst.WorldTransform = currMovTransform;
            movingInst.PrevWorldTransform = prevMovTransform;
            movingInst.HasMotionHistory = true;
            movingInst.Material.RHIMaterialAsset = matSolid;
            movingInst.Material.AlbedoColor = mdSolid.BaseColor;
            movingInst.DecalReceiverMask = 0xFFFFFFFFu;
            movingInst.CastsShadows = false;
            presWorld.Meshes.push_back(movingInst);

            RHIMaterialDesc mdCut{};
            mdCut.ShadingModel = RHIShadingModel::TexturedPBR;
            mdCut.SurfaceType = SurfaceType::Cutout;
            mdCut.CullMode = CullMode::None;
            mdCut.AlphaCutoff = 0.5f;
            mdCut.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            mdCut.AlbedoPath = tgaCutRel;
            auto matCut = std::make_shared<RHIMaterial>(mdCut);

            // Cutout front (Entity 3302) over background wall (Entity 3303)
            RenderMeshInstance cutInst{};
            cutInst.EntityID = 3302u;
            cutInst.StableUUID = 3302u;
            cutInst.NativeMesh = cutoutQuad;
            cutInst.NativeView = cutoutQuad->CaptureView();
            cutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.25f, 0.0f, -4.0f });
            cutInst.Material.RHIMaterialAsset = matCut;
            cutInst.Material.AlbedoPath = tgaCutRel;
            cutInst.Material.UseAlbedoMap = true;
            cutInst.Material.AlbedoColor = mdCut.BaseColor;
            cutInst.DecalReceiverMask = 0xFFFFFFFFu;
            cutInst.CastsShadows = false;
            presWorld.Meshes.push_back(cutInst);

            RenderMeshInstance backInst{};
            backInst.EntityID = 3303u;
            backInst.StableUUID = 3303u;
            backInst.NativeMesh = backQuad;
            backInst.NativeView = backQuad->CaptureView();
            backInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.25f, 0.0f, -5.2f });
            backInst.Material.RHIMaterialAsset = matSolid;
            backInst.Material.AlbedoColor = mdSolid.BaseColor;
            backInst.DecalReceiverMask = 0xFFFFFFFFu;
            backInst.CastsShadows = false;
            presWorld.Meshes.push_back(backInst);

            // Skeletal space6 on right (Entity 3304)
            RenderSkinInstance skinInst{};
            skinInst.EntityID = 3304u;
            skinInst.StableUUID = 3304u;
            skinInst.NativeMesh = skel;
            skinInst.NativeView = skel->CaptureView();
            skinInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.45f, 0.0f, -4.0f });
            skinInst.WorldBoundsMin = glm::vec3(1.45f, 0.0f, -4.0f) - glm::vec3(0.4f);
            skinInst.WorldBoundsMax = glm::vec3(1.45f, 0.0f, -4.0f) + glm::vec3(0.4f);
            skinInst.HasValidBounds = true;
            skinInst.DecalReceiverMask = 0xFFFFFFFFu;
            skinInst.CastsShadows = false;
            RenderPackedBoneMatrix3x4 idMat{};
            skinInst.CurrPalette = { idMat };
            skinInst.PrevPalette = { idMat };
            RenderMaterialData skinMat{};
            skinMat.RHIMaterialAsset = matSolid;
            skinMat.AlbedoColor = mdSolid.BaseColor;
            skinInst.SubmeshMaterials = { skinMat };
            presWorld.Skins.push_back(skinInst);

            RenderDecalVolume bigDecal = MakeWorldDecal(3401u, { 0.25f, 0.0f, -4.4f }, { 4.2f, 2.6f, 3.0f });
            bigDecal.MaterialPath = decVelRel;
            bigDecal.AngleFadeStart = 0.0f;
            bigDecal.AngleFadeEnd = 0.0f;
            presWorld.Decals.push_back(bigDecal);

            constexpr uint32_t W = 256u;
            constexpr uint32_t H = 160u;
            RHITexture colorTex, depthTex;
            M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubI_Pres_Color")) &&
                           depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubI_Pres_Depth")),
                           "SubI pres target init failed");

            PerspectiveCamera cam(58.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
            cam.SetPosition({ 0.0f, 0.0f, 1.5f });

            auto makePresSettings = [&](bool decalsOn) {
                SceneRenderSettings s{};
                s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                s.EnableBindlessMaterials = true;
                s.EnableDecals = decalsOn;
                s.EnableGTAO = false;
                s.EnableSSR = true;
                s.EnableTAA = true;
                s.EnableToneMapping = false;
                s.EnableSkybox = false;
                s.EnableShadows = false;
                s.EnableParticles = false;
                s.EnableStudioLightLobes = false;
                return s;
            };

            auto vt = BuildTargetsForSettings(device, makePresSettings(true), W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vt != nullptr && vt->GetVelocity() != nullptr, "SubI Velocity ViewTargets failed");

            uint32_t mx = 0u, my = 0u, cTopX = 0u, cTopY = 0u, cHoleX = 0u, cHoleY = 0u, skX = 0u, skY = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -0.90f,  0.0f, -4.0f }, mx, my) &&
                           ProjectWorldPoint(cam, W, H, {  0.25f,  0.22f, -4.0f }, cTopX, cTopY) &&
                           ProjectWorldPoint(cam, W, H, {  0.25f, -0.22f, -5.2f }, cHoleX, cHoleY) &&
                           ProjectWorldPoint(cam, W, H, {  1.45f,  0.0f, -3.35f }, skX, skY),
                           "SubI pres point projection failed");
            const size_t movIdx = static_cast<size_t>(my) * W + mx;

            // Render decals=false (frame 0 at prevMovTransform with cameraCut=true commits ViewContext previous object transform; frame 1 at currMovTransform)
            presWorld.Meshes[0].WorldTransform = prevMovTransform;
            renderer.RenderWorldView(presWorld, cam, &colorTex, &depthTex, makePresSettings(false), nullptr, vt, true);
            presWorld.Meshes[0].WorldTransform = currMovTransform;
            renderer.RenderWorldView(presWorld, cam, &colorTex, &depthTex, makePresSettings(false), nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI pres decals=false failed");
            const auto depthNoDec = ReadbackDepthD32(depthTex);
            const auto velNoDec = ReadbackRG16F(*vt->GetVelocity(), RHIResourceLayout::ShaderResource);

            // Render decals=true on identical geometry & motion (cameraCut=true on frame 0 to reset TAA/object history identically)
            presWorld.Meshes[0].WorldTransform = prevMovTransform;
            renderer.RenderWorldView(presWorld, cam, &colorTex, &depthTex, makePresSettings(true), nullptr, vt, true);
            presWorld.Meshes[0].WorldTransform = currMovTransform;
            renderer.RenderWorldView(presWorld, cam, &colorTex, &depthTex, makePresSettings(true), nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubI pres decals=true failed");
            M24_DBUF_CHECK(renderer.GetLastStage1ReceiverNormalTexture() != nullptr &&
                           renderer.GetLastOpaqueSceneNormalTexture() != nullptr,
                           "SubI pres expected Stage1GeomNormal and post-decal OpaqueSceneNormal textures");
            const auto depthWithDec = ReadbackDepthD32(depthTex);
            const auto velWithDec = ReadbackRG16F(*vt->GetVelocity(), RHIResourceLayout::ShaderResource);
            const auto stage1Nrm = ReadbackRGBA16F(*renderer.GetLastStage1ReceiverNormalTexture(), RHIResourceLayout::ShaderResource);
            const auto postNrm = ReadbackRGBA16F(*renderer.GetLastOpaqueSceneNormalTexture(), RHIResourceLayout::ShaderResource);

            M24_DBUF_CHECK(depthNoDec.size() == depthWithDec.size() && velNoDec.size() == velWithDec.size() &&
                           !depthNoDec.empty() && !velNoDec.empty(),
                           "SubI depth/velocity readback sizes invalid");
            float maxDepthDiff = 0.0f;
            float maxVelDiff = 0.0f;
            for (size_t i = 0u; i < depthNoDec.size(); ++i) {
                maxDepthDiff = std::max(maxDepthDiff, std::abs(depthNoDec[i] - depthWithDec[i]));
                maxVelDiff = std::max(maxVelDiff, std::abs(velNoDec[i].x - velWithDec[i].x));
                maxVelDiff = std::max(maxVelDiff, std::abs(velNoDec[i].y - velWithDec[i].y));
            }
            M24_DBUF_CHECK(maxDepthDiff < 1e-5f && maxVelDiff < 1e-4f && std::abs(velWithDec[movIdx].x) > 0.03f,
                           "SubI SceneDepth or Velocity altered by decals! maxDepthDiff=" + std::to_string(maxDepthDiff) +
                           ", maxVelDiff=" + std::to_string(maxVelDiff) +
                           ", movVelX=" + std::to_string(velWithDec[movIdx].x));

            // Stage1GeomNormal remains unperturbed (0,0,1) while post-decal m_OpaqueSceneNormal has tilted decal normal
            M24_DBUF_CHECK(stage1Nrm[movIdx].z > 0.95f && std::abs(stage1Nrm[movIdx].x) < 0.05f &&
                           postNrm[movIdx].x > 0.50f,
                           "SubI Stage1GeomNormal corrupted or post-decal OpaqueSceneNormal not updated");

            // ObjectID picking across decal-covered VisBuffer, Cutout top, Cutout hole background, and Skeletal space6
            const uint32_t pkMov  = renderer.PickEntity(presWorld, cam, W, H, mx, my);
            const uint32_t pkTop  = renderer.PickEntity(presWorld, cam, W, H, cTopX, cTopY);
            const uint32_t pkHole = renderer.PickEntity(presWorld, cam, W, H, cHoleX, cHoleY);
            const uint32_t pkSkel = renderer.PickEntity(presWorld, cam, W, H, skX, skY);
            M24_DBUF_CHECK(pkMov == 3301u && pkTop == 3302u && pkHole == 3303u && pkSkel == 3304u,
                           "SubI ObjectID PickEntity corrupted under decals: got (" +
                           std::to_string(pkMov) + ", " + std::to_string(pkTop) + ", " +
                           std::to_string(pkHole) + ", " + std::to_string(pkSkel) + ")");
        }

        std::cout << "  PASS SubtestI Post-Decal SSR + PlanarReflection + SceneDepth/ObjectID/Stage1Normal/Velocity Preservation\n";
        return true;
    }

    bool RunSubtestJ_TemporalCorrespondenceAndTAARejection(RHIType backend,
                                                           RHIDevice& device,
                                                           RHISceneRenderer& renderer,
                                                           const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string decRedRel   = "m24_decal_buffer_temp/m24_subJ_red_" + tag + ".kiteasset";
        const std::string decGreenRel = "m24_decal_buffer_temp/m24_subJ_green_" + tag + ".kiteasset";
        const std::string decBlueRel  = "m24_decal_buffer_temp/m24_subJ_blue_" + tag + ".kiteasset";

        auto writeSolidDecalAsset = [&](const std::string& rel, float r, float g, float b) {
            std::string s = "MaterialAsset:\n  SurfaceType: Opaque\n";
            s += "  AlbedoColor: [" + std::to_string(r) + ", " + std::to_string(g) + ", " + std::to_string(b) + ", 1.0]\n";
            s += "  Roughness: 0.92\n  Metallic: 0.0\n";
            return WriteTextFile(tempDir / std::filesystem::path(rel).filename(), s);
        };
        M24_DBUF_CHECK(writeSolidDecalAsset(decRedRel, 0.96f, 0.02f, 0.02f) &&
                       writeSolidDecalAsset(decGreenRel, 0.02f, 0.92f, 0.04f) &&
                       writeSolidDecalAsset(decBlueRel, 0.03f, 0.16f, 0.96f),
                       "SubJ write decal assets failed");

        auto makeQuad = [&](float hw, float hh, const std::string& name) {
            return RHIMesh::CreateFromRaw(
                { { -hw, -hh, 0.0f }, { hw, -hh, 0.0f }, { hw, hh, 0.0f }, { -hw, hh, 0.0f } },
                { 0u, 1u, 2u, 0u, 2u, 3u },
                std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
                { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
                glm::vec4(1.0f), name);
        };
        auto wallQuad = makeQuad(0.75f, 0.65f, "M24_SubJ_Wall");
        M24_DBUF_CHECK(wallQuad && wallQuad->IsValid(), "SubJ wallQuad invalid");

        RHIMaterialDesc mdWhite{};
        mdWhite.ShadingModel = RHIShadingModel::SolidColor;
        mdWhite.SurfaceType = SurfaceType::Opaque;
        mdWhite.BaseColor = { 0.55f, 0.55f, 0.55f, 1.0f };
        mdWhite.Roughness = 0.92f;
        auto matWhite = std::make_shared<RHIMaterial>(mdWhite);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 160u;
        PerspectiveCamera cam(58.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeTAASettings = [](GeometryVisibilityMode geomMode) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = geomMode;
            s.EnableBindlessMaterials = true;
            s.EnableDecals = true;
            s.EnableTAA = true;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnableToneMapping = false;
            s.EnableSkybox = false;
            s.EnableShadows = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            return s;
        };

        // -----------------------------------------------------------------
        // Part 1: Forward+ TAA invalidation across Spawn, Static Jitter,
        //         Move, Re-Sort, >0 -> 0 Remove, Sub-Capture, CameraCut, Resize
        // -----------------------------------------------------------------
        {
            RenderWorld world{};
            world.SceneRevision = 401u;
            world.DirectionalLight = RenderDirectionalLight{};
            world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.45f, 0.50f, 0.70f));
            world.DirectionalLight->Intensity = 1.35f;
            world.DirectionalLight->AmbientIntensity = 0.30f;
            world.DirectionalLight->CastsShadows = false;

            auto makeInst = [&](uint32_t id, const glm::vec3& pos) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = id;
                inst.NativeMesh = wallQuad;
                inst.NativeView = wallQuad->CaptureView();
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
                inst.Material.RHIMaterialAsset = matWhite;
                inst.Material.AlbedoColor = mdWhite.BaseColor;
                inst.DecalReceiverMask = 0xFFFFFFFFu;
                inst.CastsShadows = false;
                return inst;
            };
            world.Meshes.push_back(makeInst(4101u, { -0.95f, 0.0f, -4.0f }));
            world.Meshes.push_back(makeInst(4102u, { +1.05f, 0.0f, -4.0f }));

            const SceneRenderSettings fwdSettings = makeTAASettings(GeometryVisibilityMode::CPUForward);
            RHITexture colorTex, depthTex;
            M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubJ_Fwd_Color")) &&
                           depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubJ_Fwd_Depth")),
                           "SubJ fwd target init failed");
            auto vt = BuildTargetsForSettings(device, fwdSettings, W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vt && vt->Get(RHIViewTarget::MotionPreviousDepth) != nullptr, "SubJ fwd MotionPreviousDepth missing");
            auto* mpdTex = vt->Get(RHIViewTarget::MotionPreviousDepth);

            uint32_t l0x = 0u, l0y = 0u, l1x = 0u, l1y = 0u, r0x = 0u, r0y = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -1.25f, 0.0f, -4.0f }, l0x, l0y) &&
                           ProjectWorldPoint(cam, W, H, { -0.65f, 0.0f, -4.0f }, l1x, l1y) &&
                           ProjectWorldPoint(cam, W, H, { +1.05f, 0.0f, -4.0f }, r0x, r0y),
                           "SubJ point projection failed");
            const size_t idxL0 = static_cast<size_t>(l0y) * W + l0x;
            const size_t idxL1 = static_cast<size_t>(l1y) * W + l1x;
            const size_t idxR0 = static_cast<size_t>(r0y) * W + r0x;

            // 1. Converge 3 static zero-decal frames
            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, f == 0);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ zero-decal warmup failed");
            }
            M24_DBUF_CHECK(renderer.GetLastDecalCorrespondenceTexture() == nullptr, "SubJ zero-decal expects null corr");
            const auto baseMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(baseMPD[idxL0] >= 0.0f && baseMPD[idxR0] >= 0.0f, "SubJ warmup MotionPreviousDepth must be valid >= 0");

            // 2. Spawn Red decal at L0 -> invalidates L0 immediately with zero disruption at R0
            RenderDecalVolume dRed = MakeWorldDecal(4201u, { -1.25f, 0.0f, -4.0f }, { 0.48f, 0.85f, 0.8f });
            dRed.MaterialPath = decRedRel;
            dRed.SortOrder = 10;
            dRed.AngleFadeStart = 0.0f;
            dRed.AngleFadeEnd = 0.0f;
            world.Decals.push_back(dRed);

            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ spawn render failed");
            const auto spawnMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto spawnCol = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            const auto spawnCorr = ReadbackR32UInt(*renderer.GetLastDecalCorrespondenceTexture(), RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(spawnMPD[idxL0] < -0.5f && spawnMPD[idxR0] >= 0.0f &&
                           spawnCorr[idxL0] != 0u && spawnCorr[idxR0] == 0u &&
                           spawnCol[idxL0].r > spawnCol[idxL0].g * 2.2f && spawnCol[idxL0].r > 0.35f,
                           "SubJ decal spawn must reject TAA at L0 (no ghost blend), preserve R0, and stamp red immediately (mpdL0=" +
                           std::to_string(spawnMPD[idxL0]) + ", mpdR0=" + std::to_string(spawnMPD[idxR0]) +
                           ", corrL0=" + std::to_string(spawnCorr[idxL0]) + ", corrR0=" + std::to_string(spawnCorr[idxR0]) +
                           ", rgbL0=(" + std::to_string(spawnCol[idxL0].r) + "," + std::to_string(spawnCol[idxL0].g) + "," +
                           std::to_string(spawnCol[idxL0].b) + "))");

            // 3. Converge 3 static frames with Red decal & active Halton jitter -> interior hash remains stable
            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ static decal converge failed");
            }
            const auto staticMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto staticCurrCorr = ReadbackR32UInt(*renderer.GetLastDecalCorrespondenceTexture(), RHIResourceLayout::ShaderResource);
            const auto staticPrevCorr = renderer.GetLastPrevDecalCorrespondenceTexture()
                ? ReadbackR32UInt(*renderer.GetLastPrevDecalCorrespondenceTexture(), RHIResourceLayout::ShaderResource)
                : std::vector<uint32_t>{};
            const uint32_t dbgPrev = idxL0 < staticPrevCorr.size() ? staticPrevCorr[idxL0] : 0u;
            const uint32_t dbgPrevN1 = (idxL0 > 0u && (idxL0 - 1u) < staticPrevCorr.size()) ? staticPrevCorr[idxL0 - 1u] : 0u;
            M24_DBUF_CHECK(staticMPD[idxL0] >= 0.0f && staticMPD[idxR0] >= 0.0f,
                           "SubJ static decal interior pixels under TAA jitter must stay valid >= 0 (L0=" +
                           std::to_string(staticMPD[idxL0]) + ", R0=" + std::to_string(staticMPD[idxR0]) +
                           ", currCorrL0=" + std::to_string(staticCurrCorr[idxL0]) +
                           ", prevCorrL0=" + std::to_string(dbgPrev) +
                           ", mpdN1=" + std::to_string(staticMPD[idxL0 - 1u]) +
                           ", currN1=" + std::to_string(staticCurrCorr[idxL0 - 1u]) +
                           ", prevN1=" + std::to_string(dbgPrevN1) + ")");

            // 4. Move Red decal from L0 -> L1 -> BOTH L0 (uncovered) and L1 (covered) must invalidate
            world.Decals[0].WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.65f, 0.0f, -4.0f }), { 0.48f, 0.85f, 0.8f });
            world.Decals[0].WorldToLocal = glm::inverse(world.Decals[0].WorldTransform);
            world.Decals[0].BoundsCenter = { -0.65f, 0.0f, -4.0f };
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ move render failed");
            const auto moveMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto moveCol = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(moveMPD[idxL0] < -0.5f && moveMPD[idxL1] < -0.5f && moveMPD[idxR0] >= 0.0f &&
                           std::abs(moveCol[idxL0].r - moveCol[idxL0].b) < 0.08f &&
                           moveCol[idxL1].r > moveCol[idxL1].g * 2.2f,
                           "SubJ decal move must invalidate L0 & L1 cleanly without ghosting and keep R0 valid");

            // 5. Re-sort: add Green SortOrder=20 over L1, converge 2 frames, then flip Red SortOrder=30
            RenderDecalVolume dGreen = MakeWorldDecal(4202u, { -0.65f, 0.0f, -4.0f }, { 0.48f, 0.85f, 0.8f });
            dGreen.MaterialPath = decGreenRel;
            dGreen.SortOrder = 20;
            dGreen.AngleFadeStart = 0.0f;
            dGreen.AngleFadeEnd = 0.0f;
            world.Decals.push_back(dGreen);
            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ resort pre-converge failed");
            }
            const auto preSortCol = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(preSortCol[idxL1].g > preSortCol[idxL1].r * 2.2f, "SubJ expected Green on top prior to re-sort");

            world.Decals[0].SortOrder = 30;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ resort render failed");
            const auto sortMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto sortCol = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(sortMPD[idxL1] < -0.5f && sortMPD[idxR0] >= 0.0f &&
                           sortCol[idxL1].r > sortCol[idxL1].g * 2.2f,
                           "SubJ decal re-sort must invalidate L1 and immediately flip output from green to red");

            // 6. Remove all decals (>0 -> 0 transition triggers 1-frame 0u clear + TAA rejection, then returns to idle)
            world.Decals.clear();
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ remove transition render failed");
            M24_DBUF_CHECK(renderer.GetLastDecalCorrespondenceTexture() != nullptr &&
                           renderer.GetLastPrevDecalCorrespondenceTexture() != nullptr,
                           "SubJ >0 -> 0 transition must retain Prev and run 1-frame 0u clear on Curr");
            const auto clearCurr = ReadbackR32UInt(*renderer.GetLastDecalCorrespondenceTexture(), RHIResourceLayout::ShaderResource);
            const auto clearPrev = ReadbackR32UInt(*renderer.GetLastPrevDecalCorrespondenceTexture(), RHIResourceLayout::ShaderResource);
            const auto clearMPD  = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto clearCol  = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(clearCurr[idxL1] == 0u && clearPrev[idxL1] != 0u &&
                           clearMPD[idxL1] < -0.5f && clearMPD[idxR0] >= 0.0f &&
                           std::abs(clearCol[idxL1].r - clearCol[idxL1].b) < 0.08f,
                           "SubJ 1-frame 0u clear must invalidate removed decal pixel L1 cleanly with zero red ghost");

            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ post-clear idle render failed");
            M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle &&
                           renderer.GetLastDecalCorrespondenceTexture() == nullptr,
                           "SubJ 2nd zero-decal frame must return cleanly to BypassedIdle with no clear pass");

            // 7. Sub-capture isolation (CaptureDynamicReflectionProbe) + CameraCut + Viewport Resize
            world.Decals.push_back(dRed);
            RenderReflectionProbe dynProbe{};
            dynProbe.EntityID = 4301u;
            dynProbe.StableUUID = 4301u;
            dynProbe.Position = { 0.0f, 0.0f, -2.5f };
            dynProbe.DynamicCapture = true;
            dynProbe.CaptureResolution = 32u;
            dynProbe.CaptureMode = ReflectionProbeCaptureMode::Automatic;
            world.ReflectionProbes.push_back(dynProbe);
            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, false);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ probe isolation frame failed");
            }
            const auto preCutMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(preCutMPD[idxL0] >= 0.0f, "SubJ probe sub-capture must not corrupt main view decal correspondence history");

            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSettings, nullptr, vt, true);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ cameraCut frame failed");
            const auto cutMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(cutMPD[idxL0] < -0.5f && cutMPD[idxR0] < -0.5f, "SubJ CameraCut must reset all MotionPreviousDepth");

            constexpr uint32_t W2 = 192u, H2 = 128u;
            RHITexture colorSmall, depthSmall;
            M24_DBUF_CHECK(colorSmall.Init(RHITextureDesc::RenderTarget2D(W2, H2, RHITextureFormat::RGBA8_UNORM, "SubJ_Color_Resize")) &&
                           depthSmall.Init(RHITextureDesc::DepthStencil2D(W2, H2, RHITextureFormat::D32_FLOAT, "SubJ_Depth_Resize")),
                           "SubJ resized target init failed");
            PerspectiveCamera cam2(58.0f, static_cast<float>(W2) / static_cast<float>(H2), 0.1f, 100.0f);
            cam2.SetPosition({ 0.0f, 0.0f, 1.5f });
            auto vtSmall = BuildTargetsForSettings(device, fwdSettings, W2, H2, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vtSmall && vtSmall->Get(RHIViewTarget::MotionPreviousDepth) != nullptr, "SubJ small ViewTargets failed");
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam2, &colorSmall, &depthSmall, fwdSettings, nullptr, vtSmall, false);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ resize render failed");
            }
            uint32_t rx = 0u, ry = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam2, W2, H2, { -1.25f, 0.0f, -4.0f }, rx, ry), "SubJ resize point proj failed");
            const auto resizeMPD = ReadbackR32Float(*vtSmall->Get(RHIViewTarget::MotionPreviousDepth), RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(resizeMPD[static_cast<size_t>(ry) * W2 + rx] >= 0.0f,
                           "SubJ resized view stabilizes cleanly on second frame");
        }

        // -----------------------------------------------------------------
        // Part 2: Visibility Buffer + TAA: Moving Receiver Mesh Under
        //         Stationary Decal (qUV) + VisBufferResolve Correspondence
        // -----------------------------------------------------------------
        {
            auto* arena = renderer.GetGeometryArena();
            CDAGAdmittedMesh cdagPanel{}, cdagRight{};
            M24_DBUF_CHECK(CreateCDAGSurfaceMesh(arena, 924611ull, "M24_SubJ_CDAG_Move", 6, 0.65f, 0.55f, 0.0f, cdagPanel) &&
                           CreateCDAGSurfaceMesh(arena, 924612ull, "M24_SubJ_CDAG_Right", 6, 0.65f, 0.55f, 0.0f, cdagRight),
                           "SubJ CDAG build failed");

            RenderWorld visWorld{};
            visWorld.SceneRevision = 402u;
            visWorld.DirectionalLight = RenderDirectionalLight{};
            visWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.45f, 0.50f, 0.70f));
            visWorld.DirectionalLight->Intensity = 1.35f;
            visWorld.DirectionalLight->AmbientIntensity = 0.30f;
            visWorld.DirectionalLight->CastsShadows = false;

            auto makeVisInst = [&](uint32_t id, const CDAGAdmittedMesh& mesh, const glm::vec3& pos) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = id;
                inst.NativeMesh = mesh.Mesh;
                inst.NativeView = mesh.Mesh->CaptureView();
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
                inst.Material.RHIMaterialAsset = matWhite;
                inst.Material.AlbedoColor = mdWhite.BaseColor;
                inst.DecalReceiverMask = 0xFFFFFFFFu;
                inst.CastsShadows = false;
                return inst;
            };
            visWorld.Meshes.push_back(makeVisInst(4401u, cdagPanel, { -0.70f, 0.0f, -4.0f }));
            visWorld.Meshes.push_back(makeVisInst(4402u, cdagRight, { +1.05f, 0.0f, -4.0f }));

            // Stationary Blue decal wide enough to cover both prev (-0.70) and curr (-0.42) box positions
            RenderDecalVolume dBlue = MakeWorldDecal(4501u, { -0.55f, 0.0f, -4.0f }, { 1.65f, 1.15f, 1.0f });
            dBlue.MaterialPath = decBlueRel;
            dBlue.AngleFadeStart = 0.0f;
            dBlue.AngleFadeEnd = 0.0f;
            visWorld.Decals.push_back(dBlue);

            const SceneRenderSettings visSettings = makeTAASettings(GeometryVisibilityMode::VisibilityIndexed);
            RHITexture colorTex, depthTex;
            M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubJ_Vis_Color")) &&
                           depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubJ_Vis_Depth")),
                           "SubJ vis target init failed");
            auto vt = BuildTargetsForSettings(device, visSettings, W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vt && vt->Get(RHIViewTarget::MotionPreviousDepth) != nullptr, "SubJ vis MotionPreviousDepth missing");
            auto* mpdTex = vt->Get(RHIViewTarget::MotionPreviousDepth);

            uint32_t mX = 0u, mY = 0u, uX = 0u, uY = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -0.42f, 0.0f, -4.0f }, mX, mY) &&
                           ProjectWorldPoint(cam, W, H, { +1.05f, 0.0f, -4.0f }, uX, uY),
                           "SubJ vis proj failed");
            const size_t idxM = static_cast<size_t>(mY) * W + mX;
            const size_t idxU = static_cast<size_t>(uY) * W + uX;

            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(visWorld, cam, &colorTex, &depthTex, visSettings, nullptr, vt, f == 0);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ vis warmup failed");
            }
            M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().VisibilityBufferActive &&
                           renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                           renderer.GetLastReceiverMotionValidityTexture() != nullptr,
                           "SubJ vis route or ReceiverMotionValidity missing");

            // Translate moving CDAG receiver underneath stationary Blue decal (-0.70 -> -0.42):
            visWorld.Meshes[0].WorldTransform = glm::translate(glm::mat4(1.0f), { -0.42f, 0.0f, -4.0f });
            renderer.RenderWorldView(visWorld, cam, &colorTex, &depthTex, visSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ vis sliding receiver render failed");
            const auto slideMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto slideVisValid = ReadbackRGBA16F(*renderer.GetLastReceiverMotionValidityTexture(), RHIResourceLayout::ShaderResource);
            const auto slideCol = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(slideMPD[idxM] < -0.5f && slideVisValid[idxM].z < 0.5f &&
                           slideMPD[idxU] >= 0.0f && slideVisValid[idxU].z > 0.5f &&
                           slideCol[idxM].b > slideCol[idxM].r * 2.2f,
                           "SubJ moving receiver under stationary decal must invalidate Velocity MPD & VisResolve validity cleanly");

            // Converge 2 frames at new box location, then remove decal (>0 -> 0 on VisBuffer route)
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(visWorld, cam, &colorTex, &depthTex, visSettings, nullptr, vt, false);
                M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ vis post-slide stabilize failed");
            }
            visWorld.Decals.clear();
            renderer.RenderWorldView(visWorld, cam, &colorTex, &depthTex, visSettings, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubJ vis decal removal failed");
            const auto visClrMPD = ReadbackR32Float(*mpdTex, RHIResourceLayout::ShaderResource);
            const auto visClrValid = ReadbackRGBA16F(*renderer.GetLastReceiverMotionValidityTexture(), RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(visClrMPD[idxM] < -0.5f && visClrValid[idxM].z < 0.5f &&
                           visClrMPD[idxU] >= 0.0f && visClrValid[idxU].z > 0.5f,
                           "SubJ vis decal removal (>0 -> 0) must invalidate Velocity MPD & VisResolve validity while preserving unaffected pixels");
        }

        std::cout << "  PASS SubtestJ Temporal Correspondence + TAA Rejection + VisBufferResolve Validity + Sub-Capture Isolation\n";
        return true;
    }

    bool RunSubtestK_DowngradesFailuresReloadRetentionAndRTBoundary(RHIType backend,
                                                                     RHIDevice& device,
                                                                     RHISceneRenderer& renderer,
                                                                     const std::filesystem::path& tempDir) {
        std::filesystem::create_directories(tempDir);
        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const std::string tgaRedRel  = "m24_decal_buffer_temp/m24_subK_red_" + tag + ".tga";
        const std::string tgaBlueRel = "m24_decal_buffer_temp/m24_subK_blue_" + tag + ".tga";
        const std::string reloadMatRel = "m24_decal_buffer_temp/m24_subK_reload_" + tag + ".kiteasset";
        const std::string badMatRel    = "m24_decal_buffer_temp/m24_subK_bad_" + tag + ".kiteasset";

        auto writeSolidTGA = [&](const std::string& rel, uint8_t r, uint8_t g, uint8_t b) {
            return WriteCustomTGA(tempDir / std::filesystem::path(rel).filename(), 4u, 4u,
                [&](uint16_t, uint16_t, uint16_t, uint16_t) -> std::array<uint8_t, 4> { return { r, g, b, 255u }; });
        };
        M24_DBUF_CHECK(writeSolidTGA(tgaRedRel, 240u, 15u, 15u) &&
                       writeSolidTGA(tgaBlueRel, 15u, 25u, 245u),
                       "SubK write TGAs failed");

        auto saveReloadGraph = [&](const std::string& rel, const std::string& texRel, bool badNode) {
            MaterialGraphDiagnostic diag{};
            const auto doc = MakeDecalGraphDoc("SubK_" + tag, 924701ull, texRel, "", "", 0.0f, badNode);
            const auto dstPath = tempDir / std::filesystem::path(rel).filename();
            const auto stagePath = tempDir / (std::filesystem::path(rel).filename().string() + ".stage");
            if (!MaterialGraph::Save(stagePath, doc, &diag)) return false;
            const std::string serialized = FileSystem::ReadTextFile(stagePath);
            std::error_code ec;
            std::filesystem::remove(stagePath, ec);
            return !serialized.empty() && FileSystem::WriteTextFile(dstPath, serialized);
        };
        M24_DBUF_CHECK(saveReloadGraph(reloadMatRel, tgaRedRel, false) &&
                       saveReloadGraph(badMatRel, tgaRedRel, true),
                       "SubK write initial reload/bad graphs failed");

        auto wallQuad = RHIMesh::CreateFromRaw(
            { { -1.2f, -0.8f, 0.0f }, { 1.2f, -0.8f, 0.0f }, { 1.2f, 0.8f, 0.0f }, { -1.2f, 0.8f, 0.0f } },
            { 0u, 1u, 2u, 0u, 2u, 3u },
            std::vector<glm::vec3>(4u, { 0.0f, 0.0f, 1.0f }),
            { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } },
            glm::vec4(1.0f), "M24_SubK_Wall");
        auto emeraldBox = RHIMesh::CreateCube(0.8f);
        M24_DBUF_CHECK(wallQuad && wallQuad->IsValid() && emeraldBox && emeraldBox->IsValid(), "SubK meshes invalid");

        RHIMaterialDesc mdBase{};
        mdBase.ShadingModel = RHIShadingModel::SolidColor;
        mdBase.SurfaceType = SurfaceType::Opaque;
        mdBase.BaseColor = { 0.35f, 0.35f, 0.35f, 1.0f };
        mdBase.Roughness = 0.92f;
        auto matBase = std::make_shared<RHIMaterial>(mdBase);

        RenderWorld world{};
        world.SceneRevision = 501u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.45f, 0.50f, 0.70f));
        world.DirectionalLight->Intensity = 1.35f;
        world.DirectionalLight->AmbientIntensity = 0.30f;
        world.DirectionalLight->CastsShadows = false;

        RenderMeshInstance wallInst{};
        wallInst.EntityID = 4601u;
        wallInst.StableUUID = 4601u;
        wallInst.NativeMesh = wallQuad;
        wallInst.NativeView = wallQuad->CaptureView();
        wallInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.0f });
        wallInst.Material.RHIMaterialAsset = matBase;
        wallInst.Material.AlbedoColor = mdBase.BaseColor;
        wallInst.DecalReceiverMask = 0xFFFFFFFFu;
        wallInst.CastsShadows = false;
        world.Meshes.push_back(wallInst);

        RenderDecalVolume dReload = MakeWorldDecal(4701u, { -0.55f, 0.0f, -4.0f }, { 0.65f, 0.75f, 0.8f });
        dReload.MaterialPath = reloadMatRel;
        dReload.AngleFadeStart = 0.0f;
        dReload.AngleFadeEnd = 0.0f;
        world.Decals.push_back(dReload);

        // OOB, behind-camera, degenerate-scale, missing-file & ineligible-material decals on right/off-screen:
        RenderDecalVolume dBehind = MakeWorldDecal(4702u, { 0.0f, 0.0f, +10.0f }, { 1.0f, 1.0f, 1.0f });
        dBehind.MaterialPath = reloadMatRel;
        RenderDecalVolume dOOB = MakeWorldDecal(4703u, { 500.0f, 0.0f, -4.0f }, { 1.0f, 1.0f, 1.0f });
        dOOB.MaterialPath = reloadMatRel;
        RenderDecalVolume dDegenerate = MakeWorldDecal(4704u, { +0.55f, 0.0f, -4.0f }, { 0.0f, 0.0f, 0.0f });
        dDegenerate.WorldTransform = glm::translate(glm::mat4(1.0f), { +0.55f, 0.0f, -4.0f }) * glm::scale(glm::mat4(1.0f), { 0.0f, 0.0f, 0.0f });
        dDegenerate.WorldToLocal = glm::mat4(0.0f);
        dDegenerate.MaterialPath = reloadMatRel;
        RenderDecalVolume dMissing = MakeWorldDecal(4705u, { +0.55f, 0.25f, -4.0f }, { 0.45f, 0.45f, 0.8f });
        dMissing.MaterialPath = "m24_decal_buffer_temp/definitely_missing_" + tag + ".kiteasset";
        dMissing.AngleFadeStart = 0.0f;
        dMissing.AngleFadeEnd = 0.0f;
        RenderDecalVolume dIneligible = MakeWorldDecal(4706u, { +0.55f, -0.25f, -4.0f }, { 0.45f, 0.45f, 0.8f });
        dIneligible.MaterialPath = badMatRel;
        dIneligible.AngleFadeStart = 0.0f;
        dIneligible.AngleFadeEnd = 0.0f;
        world.Decals.push_back(dBehind);
        world.Decals.push_back(dOOB);
        world.Decals.push_back(dDegenerate);
        world.Decals.push_back(dMissing);
        world.Decals.push_back(dIneligible);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 160u;
        RHITexture colorTex, depthTex;
        M24_DBUF_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubK_Color")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubK_Depth")),
                       "SubK target init failed");
        PerspectiveCamera cam(58.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        uint32_t dX = 0u, dY = 0u, rMissX = 0u, rMissY = 0u;
        M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -0.55f, 0.0f, -4.0f }, dX, dY) &&
                       ProjectWorldPoint(cam, W, H, { +0.55f, 0.25f, -4.0f }, rMissX, rMissY),
                       "SubK point projection failed");
        const size_t idxDec = static_cast<size_t>(dY) * W + dX;
        const size_t idxMiss = static_cast<size_t>(rMissY) * W + rMissX;

        // 1. MSAA > 1 forced downgrade parity vs DecalsOff
        {
            SceneRenderSettings msaaOn{};
            msaaOn.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            msaaOn.MSAASamples = 4;
            msaaOn.EnableDecals = true;
            msaaOn.EnableBindlessMaterials = true;
            msaaOn.EnableToneMapping = false;
            msaaOn.EnableSkybox = false;
            msaaOn.EnableShadows = false;
            msaaOn.EnableParticles = false;
            msaaOn.EnableStudioLightLobes = false;

            SceneRenderSettings msaaOff = msaaOn;
            msaaOff.EnableDecals = false;

            auto vtMsaa = BuildTargetsForSettings(device, msaaOn, W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vtMsaa != nullptr, "SubK MSAA=4 ViewTargets failed");
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, msaaOn, nullptr, vtMsaa, true);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK MSAA=4 decals=true failed");
            const auto routeMsaa = renderer.GetLastEffectiveViewRoute();
            M24_DBUF_CHECK(routeMsaa.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface &&
                           routeMsaa.DecalRouteReason == "decal_dbuffer_requires_single_sample",
                           "SubK MSAA=4 must downgrade to FallbackBaseSurface");
            const auto colMsaaOn = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);

            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, msaaOff, nullptr, vtMsaa, true);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK MSAA=4 decals=false failed");
            const auto colMsaaOff = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_DBUF_CHECK(MeanRGBDiff(colMsaaOn, colMsaaOff) < 1e-4f,
                           "SubK MSAA=4 FallbackBaseSurface parity mismatch vs DecalsOff");
        }

        // 2. Single-sample initial Red + OOB/missing/ineligible isolation + Hot-reload retention & retirement
        SceneRenderSettings baseS{};
        baseS.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        baseS.EnableBindlessMaterials = true;
        baseS.EnableDecals = true;
        baseS.EnableToneMapping = false;
        baseS.EnableSkybox = false;
        baseS.EnableShadows = false;
        baseS.EnableParticles = false;
        baseS.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, baseS, W, H, RHITextureFormat::RGBA8_UNORM, false);
        M24_DBUF_CHECK(vt != nullptr, "SubK single-sample ViewTargets failed");

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, baseS, nullptr, vt, true);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK initial Red + OOB/missing failed");
        const auto colInitial = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_DBUF_CHECK(renderer.GetDecalCachedMaterialGenerationForTest(reloadMatRel) == 1u &&
                       colInitial[idxDec].r > colInitial[idxDec].b * 2.5f &&
                       std::abs(colInitial[idxMiss].r - colInitial[idxMiss].b) < 0.08f,
                       "SubK initial Red decal + unaffected base surface behind missing/ineligible/degenerate decals failed");

        // Forced broken hot-reload -> MUST retain generation 1 and Red visual!
        M24_DBUF_CHECK(saveReloadGraph(reloadMatRel, tgaRedRel, true), "SubK overwrite broken graph failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, baseS, nullptr, vt, false);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK broken hot-reload render failed");
        const auto& reloadFallbacks = renderer.GetLastProductViewContext().Diagnostics().GetFrame().Fallbacks;
        const bool sawRetainedDiag = std::any_of(reloadFallbacks.begin(), reloadFallbacks.end(),
            [](const std::string& msg) { return msg.find("DECAL_MAT_RELOAD_RETAINED") != std::string::npos; });
        const auto colBroken = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_DBUF_CHECK(sawRetainedDiag &&
                       renderer.GetDecalCachedMaterialGenerationForTest(reloadMatRel) == 1u &&
                       colBroken[idxDec].r > colBroken[idxDec].b * 2.5f,
                       "SubK invalid hot-reload must retain prior valid generation=1 and RED decal output");

        // Forced valid hot-reload -> swaps to generation 2 Blue & cleanly retires prior leases
        M24_DBUF_CHECK(saveReloadGraph(reloadMatRel, tgaBlueRel, false), "SubK overwrite valid blue graph failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, baseS, nullptr, vt, false);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK valid hot-reload render failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, baseS, nullptr, vt, false);
        M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK post-reload lease harvest failed");
        const auto colReloaded = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_DBUF_CHECK(renderer.GetDecalCachedMaterialGenerationForTest(reloadMatRel) == 2u &&
                       colReloaded[idxDec].b > colReloaded[idxDec].r * 2.5f &&
                       renderer.GetDecalPendingRetiredLeaseCountForTest() == 0u,
                       "SubK valid hot-reload must update to generation=2 BLUE and retire old descriptors/leases cleanly");

        // 3. M16 RT receiver vs secondary-hit boundary under RT Off (DeferredPendingM16RT + live SSR mirror)
        {
            RHIMaterialDesc mdMirror{};
            mdMirror.ShadingModel = RHIShadingModel::MetallicRoughness;
            mdMirror.SurfaceType = SurfaceType::Opaque;
            mdMirror.BaseColor = { 0.95f, 0.95f, 0.95f, 1.0f };
            mdMirror.Roughness = 0.04f;
            mdMirror.Metallic = 1.0f;
            mdMirror.EnableEnvironmentReflections = true;
            auto matMirror = std::make_shared<RHIMaterial>(mdMirror);

            RHIMaterialDesc mdEmerald{};
            mdEmerald.ShadingModel = RHIShadingModel::SolidColor;
            mdEmerald.SurfaceType = SurfaceType::Opaque;
            mdEmerald.BaseColor = { 0.04f, 0.90f, 0.18f, 1.0f };
            mdEmerald.EmissiveColor = { 0.0f, 8.0f, 0.0f };
            mdEmerald.EmissiveIntensity = 1.0f;
            mdEmerald.Roughness = 0.65f;
            auto matEmerald = std::make_shared<RHIMaterial>(mdEmerald);

            RenderWorld rtWorld{};
            rtWorld.SceneRevision = 502u;
            rtWorld.DirectionalLight = RenderDirectionalLight{};
            rtWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.45f, 0.50f, 0.70f));
            rtWorld.DirectionalLight->Intensity = 1.35f;
            rtWorld.DirectionalLight->AmbientIntensity = 0.30f;
            rtWorld.DirectionalLight->CastsShadows = false;

            RenderMeshInstance recvWall = wallInst;
            recvWall.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.7f, 0.0f, -4.0f });
            recvWall.Material.RHIMaterialAsset = matBase;
            recvWall.Material.AlbedoColor = mdBase.BaseColor;
            rtWorld.Meshes.push_back(recvWall);

            RenderMeshInstance mirrorFloor{};
            mirrorFloor.EntityID = 4602u;
            mirrorFloor.StableUUID = 4602u;
            mirrorFloor.NativeMesh = wallQuad;
            mirrorFloor.NativeView = wallQuad->CaptureView();
            mirrorFloor.WorldTransform = glm::translate(glm::mat4(1.0f), { +0.95f, -0.35f, -3.5f }) *
                                         glm::rotate(glm::mat4(1.0f), glm::radians(-75.0f), { 1.0f, 0.0f, 0.0f });
            mirrorFloor.Material.RHIMaterialAsset = matMirror;
            mirrorFloor.Material.AlbedoColor = mdMirror.BaseColor;
            mirrorFloor.Material.Roughness = 0.04f;
            mirrorFloor.Material.Metallic = 1.0f;
            mirrorFloor.DecalReceiverMask = 0u;
            mirrorFloor.CastsShadows = false;
            rtWorld.Meshes.push_back(mirrorFloor);

            RenderMeshInstance emeraldTarget{};
            emeraldTarget.EntityID = 4603u;
            emeraldTarget.StableUUID = 4603u;
            emeraldTarget.NativeMesh = emeraldBox;
            emeraldTarget.NativeView = emeraldBox->CaptureView();
            emeraldTarget.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { +1.18f, +0.32f, -4.45f }), { 1.1f, 0.9f, 0.9f });
            emeraldTarget.Material.RHIMaterialAsset = matEmerald;
            emeraldTarget.Material.AlbedoColor = mdEmerald.BaseColor;
            emeraldTarget.DecalReceiverMask = 0u;
            emeraldTarget.CastsShadows = false;
            rtWorld.Meshes.push_back(emeraldTarget);

            RenderDecalVolume rtCamDecal = MakeWorldDecal(4707u, { -0.7f, 0.0f, -4.0f }, { 0.8f, 0.8f, 0.8f });
            rtCamDecal.MaterialPath = reloadMatRel; // now BLUE (gen 2)
            rtCamDecal.AngleFadeStart = 0.0f;
            rtCamDecal.AngleFadeEnd = 0.0f;
            rtWorld.Decals.push_back(rtCamDecal);

            SceneRenderSettings rtReq = baseS;
            rtReq.EnableRayTracing = true;
            rtReq.EnableSSR = true;
            rtReq.SSRLengthPixels = 128.0f;
            rtReq.SSRStrength = 1.0f;
            auto vtRT = BuildTargetsForSettings(device, rtReq, W, H, RHITextureFormat::RGBA8_UNORM, false);
            M24_DBUF_CHECK(vtRT != nullptr, "SubK RT+SSR ViewTargets failed");
            renderer.RenderWorldView(rtWorld, cam, &colorTex, &depthTex, rtReq, nullptr, vtRT, true);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK RT boundary render failed");

            const auto& rtRoute = renderer.GetLastEffectiveViewRoute();
            const auto rtPrimPol = ResolveDecalRayTracingHitPolicy(rtRoute, DecalRayTracingRayKind::PrimaryCameraVisible);
            const auto rtSecPol  = ResolveDecalRayTracingHitPolicy(rtRoute, DecalRayTracingRayKind::SecondaryReflectionOrGI);
            M24_DBUF_CHECK(rtRoute.RayTracingMode == RayTracingIntegrationMode::DeferredPendingM16RT &&
                           rtRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                           rtPrimPol.UseCameraDBufferOnReceiver &&
                           !rtSecPol.UseCameraDBufferOnReceiver && rtSecPol.EvaluateHitGeometryOwnMaterial,
                           "SubK RT boundary must keep camera-visible NativeDBuffer and enforce base-material secondary hits");

            uint32_t camDecX = 0u, camDecY = 0u, reflX = 0u, reflY = 0u;
            M24_DBUF_CHECK(ProjectWorldPoint(cam, W, H, { -0.7f, 0.0f, -4.0f }, camDecX, camDecY) &&
                           ProjectWorldPoint(cam, W, H, { +0.95f, -0.35f, -3.5f }, reflX, reflY),
                           "SubK RT boundary point projection failed");
            const auto colRT = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            const auto& pxDec = colRT[static_cast<size_t>(camDecY) * W + camDecX];
            const auto& pxSec = colRT[static_cast<size_t>(reflY) * W + reflX];
            M24_DBUF_CHECK(pxDec.b > pxDec.r * 2.0f && pxSec.g > pxSec.b + 0.05f && pxSec.g > pxSec.r + 0.05f,
                           "SubK RT Off primary receiver uses camera DBuffer BLUE and secondary mirror reflects emerald base material cleanly (dec=" +
                           std::to_string(pxDec.r) + "," + std::to_string(pxDec.g) + "," + std::to_string(pxDec.b) +
                           " sec=" + std::to_string(pxSec.r) + "," + std::to_string(pxSec.g) + "," + std::to_string(pxSec.b) + ")");
        }

        // 4. BindlessTier == 0 live transition -> FallbackBaseSurface + DecalsOff
        {
            renderer.SetSimulateBindlessTierZeroForTest(true);
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, baseS, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK BindlessTier=0 transition failed");
            M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::FallbackBaseSurface &&
                           renderer.GetLastEffectiveViewRoute().DecalRouteReason == "decal_requires_bindless_space9_tier1",
                           "SubK BindlessTier=0 expected FallbackBaseSurface reason decal_requires_bindless_space9_tier1");
            renderer.SetSimulateBindlessTierZeroForTest(false);

            SceneRenderSettings decOff = baseS;
            decOff.EnableDecals = false;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, decOff, nullptr, vt, false);
            M24_DBUF_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubK DecalsOff transition failed");
            M24_DBUF_CHECK(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle,
                           "SubK DecalsOff expected BypassedIdle");
        }

        std::cout << "  PASS SubtestK Downgrades (MSAA=4, Tier0, DecalsOff) + OOB/Missing/Ineligible + Hot-Reload Retention & Retirement + RT Boundary\n";
        return true;
    }

    bool RunBackend(RHIType backend, const std::filesystem::path& /*outputDir*/) {
        const std::filesystem::path assetRoot = std::filesystem::path(KITE_TEST_WORKSPACE_DIR);
        FileSystem::SetAssetDirectory(assetRoot);
        const std::filesystem::path tempDir = assetRoot / "m24_decal_buffer_temp";

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        M24_DBUF_CHECK(device.Init(devDesc), "RHIDevice::Init failed");

        RHISceneRenderer renderer;
        const bool ok = renderer.Init(device) &&
                        RunSubtestA_ZeroDecalBypassParity(device, renderer) &&
                        RunSubtestB_ForwardRoutesNormalMasksAndGTAO(backend, device, renderer, tempDir) &&
                        RunSubtestC_HybridVisibilityStage1Extract(backend, device, renderer, tempDir) &&
                        RunSubtestD_OpaqueVFXMeshStage1Coverage(device, renderer) &&
                        RunSubtestE_ClusteredTileCullMaskClippingOverlapAndChannels(backend, device, renderer, tempDir) &&
                        RunSubtestF_CurvedGramSchmidtTBNMaterialGraphAndFades(backend, device, renderer, tempDir) &&
                        RunSubtestG_DeterministicOverflowAndBindlessTier0Downgrade(backend, device, renderer, tempDir) &&
                        RunSubtestH_ShadedMultiRouteParityNormalBlendAndCutout(backend, device, renderer, tempDir) &&
                        RunSubtestI_PostDecalReflectionsAndPreservation(backend, device, renderer, tempDir) &&
                        RunSubtestJ_TemporalCorrespondenceAndTAARejection(backend, device, renderer, tempDir) &&
                        RunSubtestK_DowngradesFailuresReloadRetentionAndRTBoundary(backend, device, renderer, tempDir);
        renderer.Shutdown();
        RHIBindlessRegistry::Get().Shutdown();
        const uint32_t valErrors = GetRHIValidationErrorCount();
        device.Shutdown();

        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);

        M24_DBUF_CHECK(valErrors == 0u, "Expected 0 RHI validation errors, saw " + std::to_string(valErrors));
        M24_DBUF_CHECK(ok, "M24DecalBufferTests failed");
        std::cout << "PASS M24DecalBufferTests (" << (backend == RHIType::Vulkan ? "vulkan" : "dx12") << ")\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: KiteM24DecalBufferTests <dx12|vulkan> [outDir]\n";
        return 2;
    }
    const std::string mode = argv[1];
    const std::filesystem::path outDir = (argc > 2)
        ? std::filesystem::path(argv[2])
        : (std::filesystem::current_path() / "M24DecalBuffer_out");
    try {
        if (mode == "dx12") {
            return RunBackend(RHIType::Direct3D12, outDir) ? 0 : 1;
        }
        if (mode == "vulkan") {
            return RunBackend(RHIType::Vulkan, outDir) ? 0 : 1;
        }
        std::cerr << "Unknown backend: " << mode << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
}
