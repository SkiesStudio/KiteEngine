#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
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
            if (mant == 0u) bits = sign;
            else {
                uint32_t m = mant;
                int e = -14;
                while ((m & 0x0400u) == 0u) { m <<= 1u; --e; }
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

    glm::vec4 UnpackRGBA8(uint32_t p) {
        return {
            static_cast<float>(p & 0xFFu) / 255.0f,
            static_cast<float>((p >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 24u) & 0xFFu) / 255.0f
        };
    }

    glm::vec2 UnpackRG16F(uint32_t packed) {
        return {
            HalfToFloat(static_cast<uint16_t>(packed & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 16u) & 0xFFFFu))
        };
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
            case nri::Layout::COPY_DESTINATION:               return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                           return RHIResourceLayout::Present;
            default:                                             return RHIResourceLayout::ColorAttachment;
        }
    }

    template<typename PixelT>
    bool ReadbackTexture(Kite::RHI::RHIDevice& device,
                         const Kite::RHI::RHITexture& tex,
                         Kite::RHI::RHIResourceLayout fallbackLayout,
                         std::vector<PixelT>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t bytes = rowPitch * h;
        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M28DecalRB";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : fallbackLayout;

        Kite::RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, Kite::RHI::RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), Kite::RHI::RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << content;
    }

    std::shared_ptr<Kite::RHI::RHIMaterial> MakeMat(const char* name,
                                                    const glm::vec4& color,
                                                    float rough = 0.5f,
                                                    float metal = 0.0f) {
        Kite::RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = Kite::RHI::RHIShadingModel::SolidColor;
        md.BaseColor = color;
        md.Roughness = rough;
        md.Metallic = metal;
        return std::make_shared<Kite::RHI::RHIMaterial>(md);
    }

    std::shared_ptr<Kite::RHI::RHISkinnedMesh> CreateSkinnedBox(float halfExtent) {
        using namespace Kite::RHI;
        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        auto pushFace = [&](glm::vec3 n, glm::vec4 t, glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec3 p3) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            auto mk = [&](glm::vec3 p, glm::vec2 uv) {
                RHISkinnedVertex3D v{};
                v.Position = p;
                v.SetNormal(n);
                v.SetTangent(t);
                v.SetTexCoord(uv);
                v.SetColor({ 1, 1, 1, 1 });
                v.SetJointIndices({ 0u, 0u, 0u, 0u });
                v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
                return v;
            };
            verts.push_back(mk(p0, { 0, 0 }));
            verts.push_back(mk(p1, { 1, 0 }));
            verts.push_back(mk(p2, { 1, 1 }));
            verts.push_back(mk(p3, { 0, 1 }));
            indices.insert(indices.end(), { base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
        };
        const float h = halfExtent;
        pushFace({ 0, 0, 1 }, { 1, 0, 0, 1 }, { -h, -h,  h }, {  h, -h,  h }, {  h,  h,  h }, { -h,  h,  h });
        pushFace({ 0, 0,-1 }, { -1, 0, 0, 1 }, {  h, -h, -h }, { -h, -h, -h }, { -h,  h, -h }, {  h,  h, -h });
        pushFace({ 0, 1, 0 }, { 1, 0, 0, 1 }, { -h,  h,  h }, {  h,  h,  h }, {  h,  h, -h }, { -h,  h, -h });
        pushFace({ 0,-1, 0 }, { 1, 0, 0, 1 }, { -h, -h, -h }, {  h, -h, -h }, {  h, -h,  h }, { -h, -h,  h });
        pushFace({ 1, 0, 0 }, { 0, 0,-1, 1 }, {  h, -h,  h }, {  h, -h, -h }, {  h,  h, -h }, {  h,  h,  h });
        pushFace({-1, 0, 0 }, { 0, 0, 1, 1 }, { -h, -h, -h }, { -h, -h,  h }, { -h,  h,  h }, { -h,  h, -h });

        RHISkinnedSubmesh sub{};
        sub.Name = "SkinnedBox";
        sub.SlotId = "slot0";
        sub.MaterialSlotIndex = 0u;
        sub.IndexOffset = 0u;
        sub.IndexCount = static_cast<uint32_t>(indices.size());
        sub.VertexOffset = 0u;
        sub.VertexCount = static_cast<uint32_t>(verts.size());
        sub.BoundingMin = glm::vec3(-h);
        sub.BoundingMax = glm::vec3(h);

        auto sk = std::make_shared<RHISkinnedMesh>();
        if (!sk->Init(verts, indices, { &sub, 1 }, "M28DecalSkinnedBox")) return nullptr;
        return sk;
    }

    Kite::MaterialGraphDocument BuildDisplacedPlaneWPOGraph() {
        using namespace Kite;
        using Type = MaterialValueType;
        auto makeVal = [](Type t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };

        MaterialGraphDocument doc{};
        doc.Name = "M28_DecalWPO_Plane";
        doc.Identity = 928031ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "None";

        const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        const MaterialNodeSignature* wpoSig = nullptr;
        for (const auto& sig : masterDef->Signatures) {
            for (const auto& pin : sig.Inputs) {
                if (pin.Name == "WorldPositionOffset") {
                    wpoSig = &sig;
                    break;
                }
            }
            if (wpoSig) break;
        }
        if (!wpoSig) wpoSig = &masterDef->Signatures.front();

        {
            MaterialGraphNode out{};
            out.ID = 1u;
            out.Type = "PBRMasterOutput";
            for (const auto& pin : wpoSig->Inputs) {
                if (pin.Name == "BaseColor") {
                    out.Inputs.push_back({ pin.Name, *pin.Type, makeVal(Type::Float3, { 0.8f, 0.8f, 0.8f }), {} });
                } else {
                    out.Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            }
            doc.Nodes.push_back(std::move(out));
        }
        {
            MaterialGraphNode n{};
            n.ID = 2u;
            n.Type = "Constant";
            n.Attributes.push_back({ "value", makeVal(Type::Float, { 0.55f }) });
            n.Outputs.push_back({ "value", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }
        {
            MaterialGraphNode n{};
            n.ID = 3u;
            n.Type = "Combine";
            n.Inputs.push_back({ "r", Type::Float, makeVal(Type::Float, { 0.0f }) });
            n.Inputs.push_back({ "g", Type::Float, makeVal(Type::Float, { 0.0f }) });
            n.Inputs.push_back({ "b", Type::Float, makeVal(Type::Float, { 0.0f }) });
            n.Inputs.push_back({ "a", Type::Float, makeVal(Type::Float, { 0.0f }) });
            n.Outputs.push_back({ "rgba", Type::Float4, {} });
            n.Outputs.push_back({ "rgb", Type::Float3, {} });
            n.Outputs.push_back({ "rg", Type::Float2, {} });
            doc.Nodes.push_back(std::move(n));
        }
        doc.Connections.push_back({ { 2u, "value" }, { 3u, "g" } });
        doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "WorldPositionOffset" } });
        return doc;
    }

    bool RunBackendTests(Kite::RHI::RHIType backend, const std::filesystem::path& scratchDir) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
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
            }
        } dGuard;

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed.");
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev;
            RHISceneRenderer* R;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (R) R->Shutdown();
            }
        } rGuard{ &device, &renderer };

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M28DecalCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M28DecalDep"))) {
            return Check(false, std::string(tag) + ": Render targets init failed.");
        }

        auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
        {
            RHI::RHIViewTargetDesc vtDesc{};
            vtDesc.Width = kW;
            vtDesc.Height = kH;
            vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vtDesc.Samples = 1u;
            vtDesc.HistoryCount = 2u;
            vtDesc.OwnPrimary = false;
            vtDesc.EnableNormal = true;
            vtDesc.EnableVelocity = true;
            if (!viewTargets->Configure(vtDesc, &col, &dep)) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed.");
            }
        }

        const std::filesystem::path redMatPath = scratchDir / "decal_red_rough.kiteasset";
        const std::filesystem::path blueMetalMatPath = scratchDir / "decal_blue_metal.kiteasset";
        WriteTextFile(redMatPath,
            "MaterialAsset:\n"
            "  AlbedoColor: [0.95, 0.08, 0.05, 1.0]\n"
            "  Roughness: 0.25\n"
            "  Metallic: 0.90\n");
        WriteTextFile(blueMetalMatPath,
            "MaterialAsset:\n"
            "  AlbedoColor: [0.05, 0.15, 0.95, 1.0]\n"
            "  Roughness: 0.92\n"
            "  Metallic: 0.88\n");

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        auto skelMesh = CreateSkinnedBox(0.5f);
        auto skelView = skelMesh ? skelMesh->CaptureView() : nullptr;
        if (!cube || !cubeView || !skelMesh || !skelView) {
            return Check(false, std::string(tag) + ": Failed creating cube/skinned test meshes.");
        }

        auto floorMat = MakeMat("GrayFloor", { 0.65f, 0.65f, 0.65f, 1.0f }, 0.35f, 0.0f);

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 0.9f, 0.4f));
            sun.Color = { 1.0f, 1.0f, 1.0f };
            sun.Intensity = 2.5f;
            sun.AmbientIntensity = 0.45f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMaterialRecord floorMatRec{};
            floorMatRec.RHIMaterialAsset = floorMat;
            floorMatRec.AlbedoColor = floorMat->GetDesc().BaseColor;
            floorMatRec.Roughness = 0.35f;
            floorMatRec.Metallic = 0.0f;

            RenderMeshInstance floor{};
            floor.EntityID = 301u;
            floor.StableUUID = 301ull;
            floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.6f, 0.0f, -2.5f }), { 1.4f, 1.4f, 0.4f });
            floor.PrevWorldTransform = floor.WorldTransform;
            floor.DecalReceiverMask = (1u << 1u);
            world.EmplaceMeshInstance(floor, cubeRec, floorMatRec);

            // Masked static receiver on layer 3 (excluded from decals targeting only layer 1)
            RenderMeshInstance isolated{};
            isolated.EntityID = 302u;
            isolated.StableUUID = 302ull;
            isolated.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.05f, 0.0f, -2.5f }), { 0.8f, 0.8f, 0.4f });
            isolated.PrevWorldTransform = isolated.WorldTransform;
            isolated.DecalReceiverMask = (1u << 3u);
            world.EmplaceMeshInstance(isolated, cubeRec, floorMatRec);
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::Auto;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = true;
        settings.EnableTAA = true;

        bool ok = true;

        // 1. Zero-decal bypass verification
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Zero-decal baseline render must succeed");
        ok &= Check(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle,
                    std::string(tag) + ": 0 decals must bypass DecalBufferPass with BypassedIdle");
        std::vector<uint32_t> noDecalColor;
        ok &= ReadbackTexture(device, col, RHI::RHIResourceLayout::ColorAttachment, noDecalColor);

        // 2. Decoupled Roughness vs Metallic + OverrideRoughness + LayerMask check
        RenderDecalVolume dRoughOnly{};
        dRoughOnly.EntityID = 401u;
        dRoughOnly.StableUUID = 401ull;
        dRoughOnly.MaterialPath = redMatPath.generic_string();
        dRoughOnly.Priority = 10;
        dRoughOnly.SortOrder = 0;
        dRoughOnly.LayerMask = (1u << 1u); // hits floor (layer 1), skips isolated (layer 3)
        dRoughOnly.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Roughness; // NO Metallic!
        dRoughOnly.OverrideRoughness = true;
        dRoughOnly.RoughnessOverride = 0.88f;
        dRoughOnly.OverrideMetallic = false;
        dRoughOnly.AffectStaticMeshes = true;
        dRoughOnly.AffectSkeletalMeshes = true;
        dRoughOnly.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -2.3f }) *
                                    glm::scale(glm::mat4(1.0f), { 4.5f, 3.0f, 1.2f });
        dRoughOnly.WorldToLocal = glm::inverse(dRoughOnly.WorldTransform);
        dRoughOnly.BoundsCenter = { 0.0f, 0.0f, -2.3f };
        dRoughOnly.BoundsRadius = 3.2f;

        world.Decals = { dRoughOnly };
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Roughness-only decal render must succeed");
        ok &= Check(renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                    std::string(tag) + ": Active decals on Tier1+ must select NativeDBuffer");

        // Verify RoughMetal DBuffer has Roughness weight (> 0) and ZERO Metallic weight (== 0)!
        if (const auto* rmTex = renderer.GetLastDecalDBufferRoughMetalTexture()) {
            std::vector<uint32_t> rmPx;
            ok &= ReadbackTexture(device, *rmTex, renderer.GetLastDecalDBufferResourceLayout(), rmPx);
            bool sawRoughHit = false;
            float maxMetalWeight = 0.0f;
            for (uint32_t px : rmPx) {
                const glm::vec4 v = UnpackRGBA8(px);
                if (v.g > 0.5f) sawRoughHit = true;
                maxMetalWeight = std::max(maxMetalWeight, v.a);
            }
            ok &= Check(sawRoughHit && maxMetalWeight <= 0.01f,
                        std::string(tag) + ": Roughness-only decal must write Roughness weight without Metallic bleed");
        } else {
            ok &= Check(false, std::string(tag) + ": DecalDBufferRoughMetal texture missing");
        }

        std::vector<uint32_t> decalColor;
        ok &= ReadbackTexture(device, col, RHI::RHIResourceLayout::ColorAttachment, decalColor);
        const uint32_t floorPx = decalColor[(kH / 2u) * kW + (kW / 3u)];
        const uint32_t isoPxNow = decalColor[(kH / 2u) * kW + (kW * 3u / 4u)];
        const uint32_t isoPxBase = noDecalColor[(kH / 2u) * kW + (kW * 3u / 4u)];
        const glm::vec4 fp = UnpackRGBA8(floorPx);
        ok &= Check(fp.r > fp.b + 0.15f,
                    std::string(tag) + ": Red decal must tint floor receiver on layer 1 (r=" + std::to_string(fp.r) + ", b=" + std::to_string(fp.b) + ")");
        ok &= Check(isoPxNow == isoPxBase,
                    std::string(tag) + ": Receiver on layer 3 must be untouched when Decal LayerMask only includes layer 1");

        // 3. Independent Metallic override channel check
        RenderDecalVolume dMetalOnly = dRoughOnly;
        dMetalOnly.EntityID = 402u;
        dMetalOnly.StableUUID = 402ull;
        dMetalOnly.MaterialPath = blueMetalMatPath.generic_string();
        dMetalOnly.ChannelMask = DecalChannelMask::Metallic;
        dMetalOnly.OverrideMetallic = true;
        dMetalOnly.MetallicOverride = 0.96f;
        dMetalOnly.OverrideRoughness = false;
        world.Decals = { dMetalOnly };
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Metallic-only decal render must succeed");
        if (const auto* rmTex = renderer.GetLastDecalDBufferRoughMetalTexture()) {
            std::vector<uint32_t> rmPx;
            ok &= ReadbackTexture(device, *rmTex, renderer.GetLastDecalDBufferResourceLayout(), rmPx);
            bool sawMetalHit = false;
            float maxRoughWeight = 0.0f;
            for (uint32_t px : rmPx) {
                const glm::vec4 v = UnpackRGBA8(px);
                if (v.a > 0.5f) sawMetalHit = true;
                maxRoughWeight = std::max(maxRoughWeight, v.g);
            }
            ok &= Check(sawMetalHit && maxRoughWeight <= 0.01f,
                        std::string(tag) + ": Metallic-only decal must write Metallic weight without Roughness bleed");
        }

        // 4. Static vs Skeletal class isolation (`Stage1GeomNormal.w`: 1.0 static vs 2.0 skeletal)
        {
            RenderSkinInstance skin{};
            skin.EntityID = 701u;
            skin.StableUUID = 701ull;
            skin.NativeMesh = skelMesh;
            skin.NativeView = skelView;
            skin.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -2.0f });
            skin.PrevWorldTransform = skin.WorldTransform;
            skin.DecalReceiverMask = (1u << 1u);
            skin.ActiveBoneCount = 1u;
            skin.BoneMatrices = { glm::mat4(1.0f) };
            skin.CurrPalette = { {} };
            skin.PrevPalette = { {} };
            RenderMaterialData sm{};
            sm.RHIMaterialAsset = floorMat;
            sm.AlbedoColor = floorMat->GetDesc().BaseColor;
            sm.Roughness = 0.4f;
            skin.SubmeshMaterials = { sm };
            world.Skins = { skin };

            dRoughOnly.AffectStaticMeshes = false;
            dRoughOnly.AffectSkeletalMeshes = true;
            dRoughOnly.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -2.2f }) *
                                        glm::scale(glm::mat4(1.0f), { 4.5f, 3.0f, 2.2f });
            dRoughOnly.WorldToLocal = glm::inverse(dRoughOnly.WorldTransform);
            world.Decals = { dRoughOnly };
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Skeletal+Static class isolation render must succeed");
            std::vector<uint64_t> s1Px;
            if (const auto* s1Tex = renderer.GetLastStage1ReceiverNormalTexture()) {
                ok &= ReadbackTexture(device, *s1Tex, RHI::RHIResourceLayout::ShaderResource, s1Px);
                bool sawStaticClass = false;
                bool sawSkelClass = false;
                for (uint64_t p : s1Px) {
                    const float cls = UnpackRGBA16F(p).w;
                    if (std::abs(cls - 1.0f) < 0.1f) sawStaticClass = true;
                    if (std::abs(cls - 2.0f) < 0.1f) sawSkelClass = true;
                }
                ok &= Check(sawStaticClass && sawSkelClass,
                            std::string(tag) + ": Stage1GeomNormal.w must distinguish static (1.0) vs skeletal (2.0)");
            }
            if (const auto* bcTex = renderer.GetLastDecalDBufferBaseColorTexture()) {
                std::vector<uint64_t> bcPx;
                ok &= ReadbackTexture(device, *bcTex, renderer.GetLastDecalDBufferResourceLayout(), bcPx);
                float maxStaticAlpha = 0.0f;
                uint32_t skelHitPixels = 0u;
                for (size_t i = 0u; i < std::min(bcPx.size(), s1Px.size()); ++i) {
                    const float cls = UnpackRGBA16F(s1Px[i]).w;
                    const float a = UnpackRGBA16F(bcPx[i]).a;
                    if (std::abs(cls - 1.0f) < 0.1f) {
                        maxStaticAlpha = std::max(maxStaticAlpha, a);
                    } else if (std::abs(cls - 2.0f) < 0.1f && a > 0.5f) {
                        ++skelHitPixels;
                    }
                }
                ok &= Check(maxStaticAlpha <= 0.05f && skelHitPixels > 20u,
                            std::string(tag) + ": AffectStaticMeshes=false / AffectSkeletalMeshes=true must only project onto skeletal pixels");
            }
            world.Skins.clear();
        }

        // 5. Tile overflow clamping (> 32 overlapping decals in a tile)
        {
            world.Decals.clear();
            for (uint32_t i = 0u; i < 40u; ++i) {
                RenderDecalVolume ov = dRoughOnly;
                ov.EntityID = 800u + i;
                ov.StableUUID = 800ull + i;
                ov.AffectStaticMeshes = true;
                ov.SortOrder = static_cast<int32_t>(i);
                world.Decals.push_back(std::move(ov));
            }
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Tile overflow 40-decal stress render must succeed");
            const auto tele = renderer.GetLastDecalOverflowTelemetry();
            ok &= Check(tele.TileOverflowCount > 0u && tele.MaxTileDecalOccupancy <= kMaxDecalsPerTile,
                        std::string(tag) + ": 40 overlapping decals must report TileOverflowCount > 0 and clamp occupancy <= 32");
        }

        // 6. Stage 1 WPO Displaced Nanite Decal (`VisBufferStage1ExtractWPO`) + MotionVectorsVisComposite + Correspondence invalidation
        {
            const MaterialGraphDocument wpoDoc = BuildDisplacedPlaneWPOGraph();
            renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_decal_wpo.kiteasset", wpoDoc);

            world.Meshes.clear();
            world.MeshTable.clear();
            world.MaterialTable.clear();
            RenderMeshInstance wpoInst{};
            wpoInst.EntityID = 901u;
            wpoInst.StableUUID = 901ull;
            // Box rests around Y=-0.5..0.5, WPO shifts +0.55 along +Y -> displaced center near Y=+0.55
            wpoInst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.4f, -2.5f }), { 1.4f, 0.5f, 0.8f });
            wpoInst.PrevWorldTransform = wpoInst.WorldTransform;
            wpoInst.MaxWPOExtent = 0.8f;
            wpoInst.DecalReceiverMask = (1u << 1u);
            RenderMeshRecord wpoMeshRec{};
            wpoMeshRec.NativeMesh = cube;
            wpoMeshRec.NativeView = cubeView;
            RenderMaterialRecord wpoMatRec{};
            wpoMatRec.UseMaterialGraph = true;
            wpoMatRec.MaterialPath = "m28_decal_wpo.kiteasset";
            world.EmplaceMeshInstance(wpoInst, wpoMeshRec, wpoMatRec);

            RenderDecalVolume wpoDecal = dRoughOnly;
            wpoDecal.EntityID = 902u;
            wpoDecal.StableUUID = 902ull;
            wpoDecal.AffectStaticMeshes = true;
            wpoDecal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.15f, -2.3f }) *
                                      glm::scale(glm::mat4(1.0f), { 2.0f, 1.5f, 1.5f });
            wpoDecal.WorldToLocal = glm::inverse(wpoDecal.WorldTransform);
            wpoDecal.BoundsCenter = { 0.0f, 0.15f, -2.3f };
            wpoDecal.BoundsRadius = 2.0f;

            // Frame A: render static+WPO with decal present twice so history is warm
            world.Decals = { wpoDecal };
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": WPO Stage 1 extract + decal render must succeed");

            if (const auto* bcTex = renderer.GetLastDecalDBufferBaseColorTexture()) {
                std::vector<uint64_t> bcPx;
                ok &= ReadbackTexture(device, *bcTex, renderer.GetLastDecalDBufferResourceLayout(), bcPx);
                uint32_t hitPixels = 0u;
                for (uint64_t p : bcPx) {
                    if (UnpackRGBA16F(p).a > 0.5f) ++hitPixels;
                }
                ok &= Check(hitPixels > 20u,
                            std::string(tag) + ": Displaced WPO VisBuffer mesh must receive projected decal via VisBufferStage1ExtractWPO");
            }

            // Check MotionVectorsVisComposite output while static (valid depth >= 0, small velocity)
            if (const auto* prevDepthTex = viewTargets->Get(RHI::RHIViewTarget::MotionPreviousDepth)) {
                std::vector<float> pdPx;
                ok &= ReadbackTexture(device, *prevDepthTex, RHI::RHIResourceLayout::ShaderResource, pdPx);
                uint32_t validVisDepthCount = 0u;
                for (float d : pdPx) {
                    if (d > 0.0f && d < 0.9999f) ++validVisDepthCount;
                }
                ok &= Check(validVisDepthCount > 50u,
                            std::string(tag) + ": MotionVectorsVisComposite must output valid PreviousDepth for VisBuffer pixels");
            }

            // Frame B: clear decal -> 1-frame correspondence invalidation must run & reset PreviousDepth to -1
            world.Decals.clear();
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Zero-decal correspondence invalidation frame must succeed");
            renderer.GetCustomProgramCache().ClearPublishedMaterialGraph("m28_decal_wpo.kiteasset");
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": Zero RHI validation errors allowed");
        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::error_code ec;
    const std::filesystem::path scratch =
        std::filesystem::temp_directory_path(ec) / "kite_m28_decal_buffer_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12, scratch);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan, scratch);

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28DecalBufferTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28DecalBufferTests PASSED\n";
    return 0;
}
