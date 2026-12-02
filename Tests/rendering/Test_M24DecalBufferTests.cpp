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
                        RunSubtestD_OpaqueVFXMeshStage1Coverage(device, renderer);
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
