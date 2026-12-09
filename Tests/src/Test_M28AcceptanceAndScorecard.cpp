#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <Kite/DecalData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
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
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

    struct Options {
        uint32_t Frames = 6u;
        uint32_t Width = 512u;
        uint32_t Height = 288u;
        bool Validation = true;
        bool Soak = false;
        std::string Backend = "all";
        std::filesystem::path ExportCapturesDir;
    };

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << content;
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:        return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:  return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:         return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:             return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:        return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                 return RHIResourceLayout::Present;
            default:                                   return RHIResourceLayout::ColorAttachment;
        }
    }

    bool ReadbackRGBA8(Kite::RHI::RHIDevice& device,
                       const Kite::RHI::RHITexture& tex,
                       std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * 4u;
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t bytes = static_cast<uint64_t>(rowPitch) * h;

        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M28AcceptRB";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : Kite::RHI::RHIResourceLayout::ColorAttachment;

        Kite::RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, Kite::RHI::RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), Kite::RHI::RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRowBytes);
        }
        rb.Unmap();
        return true;
    }

    void ExportPNGIfRequested(const Options& opts,
                              const char* tag,
                              const char* filenameStem,
                              uint32_t w,
                              uint32_t h,
                              const std::vector<uint32_t>& rgbaPixels) {
        if (opts.ExportCapturesDir.empty() || rgbaPixels.size() != static_cast<size_t>(w) * h) return;
        std::error_code ec;
        std::filesystem::create_directories(opts.ExportCapturesDir, ec);
        const std::filesystem::path outPath =
            opts.ExportCapturesDir / (std::string(tag) + "_" + filenameStem + ".png");
        stbi_write_png(outPath.string().c_str(),
                       static_cast<int>(w),
                       static_cast<int>(h),
                       4,
                       rgbaPixels.data(),
                       static_cast<int>(w * 4u));
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.empty() || a.size() != b.size()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const double r0 = static_cast<double>(a[i] & 0xFFu) / 255.0;
            const double g0 = static_cast<double>((a[i] >> 8u) & 0xFFu) / 255.0;
            const double b0 = static_cast<double>((a[i] >> 16u) & 0xFFu) / 255.0;
            const double r1 = static_cast<double>(b[i] & 0xFFu) / 255.0;
            const double g1 = static_cast<double>((b[i] >> 8u) & 0xFFu) / 255.0;
            const double b1 = static_cast<double>((b[i] >> 16u) & 0xFFu) / 255.0;
            sumSq += (r0 - r1) * (r0 - r1) + (g0 - g1) * (g0 - g1) + (b0 - b1) * (b0 - b1);
        }
        const double mse = sumSq / (3.0 * static_cast<double>(a.size()));
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10(1.0 / mse);
    }

    bool HasNonBlackPixel(const std::vector<uint32_t>& pixels) {
        for (uint32_t p : pixels) {
            if ((p & 0x00FFFFFFu) != 0u) return true;
        }
        return false;
    }

    double Percentile(std::vector<double> values, double pct) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        const double idx = std::clamp(pct, 0.0, 1.0) * static_cast<double>(values.size() - 1u);
        const size_t lo = static_cast<size_t>(idx);
        const size_t hi = std::min(lo + 1u, values.size() - 1u);
        const double frac = idx - static_cast<double>(lo);
        return values[lo] * (1.0 - frac) + values[hi] * frac;
    }

    std::shared_ptr<Kite::RHI::RHIMaterial> MakeMat(const char* name,
                                                    const glm::vec4& color,
                                                    float rough,
                                                    float metal,
                                                    float clearcoat = 0.0f) {
        Kite::RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = Kite::RHI::RHIShadingModel::SolidColor;
        md.BaseColor = color;
        md.Roughness = rough;
        md.Metallic = metal;
        md.ClearcoatStrength = clearcoat;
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
        if (!sk->Init(verts, indices, { &sub, 1 }, "M28AcceptSkinnedBox")) return nullptr;
        return sk;
    }

    Kite::MaterialGraphDocument MakeExtendedGraph(const char* name, uint64_t identity) {
        using namespace Kite;
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        if (const auto* surfDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
            surfDef && !surfDef->Signatures.empty()) {
            const auto& fullSig = surfDef->Signatures.back();
            for (auto& node : doc.Nodes) {
                if (node.Type == "PBRMasterOutput") {
                    node.Inputs.clear();
                    for (const auto& pin : fullSig.Inputs) {
                        node.Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                    }
                }
            }
        }
        return doc;
    }

    void SetPin(Kite::MaterialGraphDocument& doc, const char* name,
                Kite::MaterialValueType t, std::initializer_list<float> vals) {
        Kite::MaterialValue v{};
        v.Type = t;
        v.Components.assign(vals.begin(), vals.end());
        for (auto& n : doc.Nodes) {
            if (n.Type == "PBRMasterOutput") {
                for (auto& p : n.Inputs) {
                    if (p.Name == name) p.Default = v;
                }
            }
        }
    }

    Kite::MaterialGraphDocument BuildWPOGraph(uint64_t identity) {
        using namespace Kite;
        using Type = MaterialValueType;
        auto makeVal = [](Type t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };
        MaterialGraphDocument doc = MakeExtendedGraph("M28_AcceptWPO", identity);
        SetPin(doc, "BaseColor", Type::Float3, { 0.30f, 0.72f, 0.88f });
        SetPin(doc, "Roughness", Type::Float, { 0.35f });
        SetPin(doc, "Metallic", Type::Float, { 0.25f });

        uint64_t nid = 10u;
        MaterialGraphNode cNode{};
        cNode.ID = nid++;
        cNode.Type = "Constant";
        cNode.Attributes.push_back({ "value", makeVal(Type::Float, { 0.14f }) });
        cNode.Outputs.push_back({ "value", Type::Float, {} });
        const uint64_t cId = cNode.ID;
        doc.Nodes.push_back(std::move(cNode));

        MaterialGraphNode vNode{};
        vNode.ID = nid++;
        vNode.Type = "ConstructVector3";
        vNode.Inputs.push_back({ "x", Type::Float, makeVal(Type::Float, { 0.0f }), {} });
        vNode.Inputs.push_back({ "y", Type::Float, makeVal(Type::Float, { 0.0f }), {} });
        vNode.Inputs.push_back({ "z", Type::Float, makeVal(Type::Float, { 0.0f }), {} });
        vNode.Outputs.push_back({ "result", Type::Float3, {} });
        const uint64_t vId = vNode.ID;
        doc.Nodes.push_back(std::move(vNode));

        const uint64_t outId = doc.Nodes.front().ID;
        doc.Connections.push_back({ { cId, "value" }, { vId, "y" } });
        doc.Connections.push_back({ { vId, "result" }, { outId, "WorldPositionOffset" } });
        return doc;
    }

    bool ConfigureView(uint32_t w,
                       uint32_t h,
                       Kite::RHI::RHITexture& col,
                       Kite::RHI::RHITexture& dep,
                       const std::shared_ptr<Kite::RHI::RHIViewTargets>& vt) {
        using namespace Kite;
        auto cd = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, "M28AcceptCol");
        cd.Usage = cd.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto dd = RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, "M28AcceptDep");
        if (!col.Init(cd) || !dep.Init(dd)) return false;

        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = w;
        vtd.Height = h;
        vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        vtd.Samples = 1u;
        vtd.HistoryCount = 2u;
        vtd.OwnPrimary = false;
        vtd.EnableNormal = true;
        vtd.EnableVelocity = true;
        vtd.UseTransientIntermediates = true;
        return vt->Configure(vtd, &col, &dep);
    }

    bool RunBackend(Kite::RHI::RHIType backend,
                    const Options& opts,
                    const std::filesystem::path& scratchDir) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = opts.Validation;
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

        auto& svc = RenderService::Get();
        if (!svc.Init() || !svc.GetSceneRendererForTest()) {
            return Check(false, std::string(tag) + ": RenderService::Init failed.");
        }
        struct ServiceGuard {
            RHI::RHIDevice* Dev;
            RenderService* S;
            ~ServiceGuard() {
                if (Dev) Dev->WaitIdle();
                if (S) S->Shutdown();
            }
        } sGuard{ &device, &svc };
        RHISceneRenderer& renderer = *svc.GetSceneRendererForTest();

        RHI::RHITexture col, dep;
        auto vt = std::make_shared<RHI::RHIViewTargets>();
        if (!ConfigureView(opts.Width, opts.Height, col, dep, vt)) {
            return Check(false, std::string(tag) + ": ConfigureView failed.");
        }

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto sphere = RHI::RHIMesh::CreateSphere(0.75f, 28u, 18u);
        auto skelMesh = CreateSkinnedBox(0.55f);
        if (!cube || !sphere || !skelMesh) return false;
        auto cubeView = cube->CaptureView();
        auto sphereView = sphere->CaptureView();
        auto skelView = skelMesh->CaptureView();

        const float aspect = static_cast<float>(opts.Width) / static_cast<float>(opts.Height);
        bool ok = true;

        // =========================================================================
        // Fixture 1: M28_ProbeParityAndOctahedral (Cubemap vs Octahedral >= 42 dB)
        // =========================================================================
        {
            auto chromeMat = MakeMat("ProbeChrome", { 0.90f, 0.90f, 0.92f, 1.0f }, 0.08f, 0.95f);
            auto warmWallMat = MakeMat("WarmWall", { 0.85f, 0.30f, 0.12f, 1.0f }, 0.65f, 0.0f);
            auto coolWallMat = MakeMat("CoolWall", { 0.14f, 0.42f, 0.90f, 1.0f }, 0.65f, 0.0f);
            auto floorMat = MakeMat("ProbeFloor", { 0.45f, 0.48f, 0.50f, 1.0f }, 0.50f, 0.0f);

            RenderWorld f1{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.35f, 0.85f, 0.40f));
            sun.Intensity = 2.2f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            f1.DirectionalLight = sun;

            auto addMesh = [&](uint32_t id, const std::shared_ptr<RHI::RHIMesh>& m,
                               const std::shared_ptr<const RHI::RHIMeshView>& v,
                               const glm::mat4& xf, const std::shared_ptr<RHI::RHIMaterial>& mat) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = static_cast<uint64_t>(id);
                inst.WorldTransform = xf;
                inst.PrevWorldTransform = xf;
                RenderMeshRecord meshRec{};
                meshRec.NativeMesh = m;
                meshRec.NativeView = v;
                RenderMaterialRecord matRec{};
                matRec.RHIMaterialAsset = mat;
                matRec.AlbedoColor = mat->GetDesc().BaseColor;
                matRec.Roughness = mat->GetDesc().Roughness;
                matRec.Metallic = mat->GetDesc().Metallic;
                f1.EmplaceMeshInstance(inst, meshRec, matRec);
            };

            addMesh(101u, sphere, sphereView, glm::translate(glm::mat4(1.0f), { 0.0f, 0.2f, -2.5f }), chromeMat);
            addMesh(102u, cube, cubeView, glm::scale(glm::translate(glm::mat4(1.0f), { -2.4f, 0.5f, -2.5f }), { 0.4f, 3.0f, 4.0f }), warmWallMat);
            addMesh(103u, cube, cubeView, glm::scale(glm::translate(glm::mat4(1.0f), { 2.4f, 0.5f, -2.5f }), { 0.4f, 3.0f, 4.0f }), coolWallMat);
            addMesh(104u, cube, cubeView, glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, -2.5f }), { 5.0f, 0.2f, 5.0f }), floorMat);

            RenderReflectionProbe probe{};
            probe.EntityID = 150u;
            probe.StableUUID = 150ull;
            probe.Position = { 0.0f, 0.4f, -2.5f };
            probe.BoxExtents = { 6.0f, 4.0f, 6.0f };
            probe.DynamicCapture = true;
            probe.CaptureResolution = 128u;
            probe.Intensity = 1.25f;
            probe.ParallaxCorrected = true;
            f1.ReflectionProbes.push_back(probe);

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.35f, 1.2f });
            cam.SetPerspective(55.0f, aspect, 0.1f, 100.0f);

            SceneRenderSettings s = Kite::TestSupport::MakeMinimalRenderSettings();
            s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            s.EnableClusteredLighting = true;
            s.EnableBindlessMaterials = true;
            s.EnableShadows = false;
            s.EnableSkybox = false;
            s.EnableTAA = false;

            ViewRequest req{};
            req.Kind = RenderViewKind::Main;
            req.Width = opts.Width;
            req.Height = opts.Height;
            req.Camera = cam;
            req.CameraCut = true;
            req.ColorTarget = &col;
            req.DepthTarget = &dep;
            req.ViewTargets = vt;

            // Cubemap baseline
            s.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;
            f1.ReflectionProbes.front().StorageMode = ReflectionProbeStorageMode::Cubemap;
            req.Settings = s;
            req.ProfilerFrameIndex = 10u;
            svc.InvalidateDynamicReflectionProbe(150u, 150ull, "m28_accept_cube");
            const RenderResult rCube = svc.RenderView(f1, req);
            std::vector<uint32_t> cubePx;
            ok &= Check(rCube.Success && ReadbackRGBA8(device, col, cubePx) && HasNonBlackPixel(cubePx),
                        std::string(tag) + " M28_ProbeParityAndOctahedral Cubemap PASS");
            ExportPNGIfRequested(opts, tag, "M28_ProbeParityAndOctahedral_cube", opts.Width, opts.Height, cubePx);

            // Octahedral comparison
            s.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
            f1.ReflectionProbes.front().StorageMode = ReflectionProbeStorageMode::Octahedral;
            req.Settings = s;
            req.ProfilerFrameIndex = 11u;
            svc.InvalidateDynamicReflectionProbe(150u, 150ull, "m28_accept_oct");
            const RenderResult rOct = svc.RenderView(f1, req);
            std::vector<uint32_t> octPx;
            ok &= Check(rOct.Success && ReadbackRGBA8(device, col, octPx) && HasNonBlackPixel(octPx),
                        std::string(tag) + " M28_ProbeParityAndOctahedral Octahedral PASS");
            ExportPNGIfRequested(opts, tag, "M28_ProbeParityAndOctahedral_oct", opts.Width, opts.Height, octPx);

            const double probePsnr = ComputePSNR(cubePx, octPx);
            std::cout << "[SCORECARD] backend=" << tag << " fixture=M28_ProbeParityAndOctahedral"
                      << " cubemap_vs_oct_psnr=" << probePsnr << " dB\n";
            ok &= Check(probePsnr >= 42.0,
                        std::string(tag) + " M28_ProbeParityAndOctahedral PSNR >= 42.0 dB");
        }

        // =========================================================================
        // Fixture 2: M28_LayeredDecalsAndMasks (Vis vs Forward + Tile Cull + <= 0.50ms)
        // =========================================================================
        {
            const std::filesystem::path dRedPath = scratchDir / (std::string(tag) + "_accept_dred.kiteasset");
            const std::filesystem::path dBluePath = scratchDir / (std::string(tag) + "_accept_dblue.kiteasset");
            WriteTextFile(dRedPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.92, 0.14, 0.08, 1.0]\n"
                "  Roughness: 0.85\n"
                "  Metallic: 0.10\n");
            WriteTextFile(dBluePath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.10, 0.45, 0.95, 1.0]\n"
                "  Roughness: 0.18\n"
                "  Metallic: 0.90\n");

            auto recvMat = MakeMat("AcceptRecv", { 0.62f, 0.62f, 0.64f, 1.0f }, 0.38f, 0.05f);

            RenderWorld f2{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.25f, 0.88f, 0.45f));
            sun.Intensity = 2.4f;
            sun.AmbientIntensity = 0.30f;
            sun.CastsShadows = false;
            f2.DirectionalLight = sun;

            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMaterialRecord recvMatRec{};
            recvMatRec.RHIMaterialAsset = recvMat;
            recvMatRec.AlbedoColor = recvMat->GetDesc().BaseColor;
            recvMatRec.Roughness = 0.38f;

            RenderMeshInstance floor{};
            floor.EntityID = 201u;
            floor.StableUUID = 201ull;
            floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.55f, 0.0f, -2.5f }), { 1.6f, 1.6f, 0.4f });
            floor.PrevWorldTransform = floor.WorldTransform;
            floor.DecalReceiverMask = (1u << 1u);
            f2.EmplaceMeshInstance(floor, cubeRec, recvMatRec);

            RenderMeshInstance isolated{};
            isolated.EntityID = 202u;
            isolated.StableUUID = 202ull;
            isolated.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.15f, 0.0f, -2.5f }), { 0.9f, 0.9f, 0.4f });
            isolated.PrevWorldTransform = isolated.WorldTransform;
            isolated.DecalReceiverMask = (1u << 3u);
            f2.EmplaceMeshInstance(isolated, cubeRec, recvMatRec);

            RenderSkinInstance skin{};
            skin.EntityID = 203u;
            skin.StableUUID = 203ull;
            skin.NativeMesh = skelMesh;
            skin.NativeView = skelView;
            skin.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.55f, 0.2f, -1.9f });
            skin.PrevWorldTransform = skin.WorldTransform;
            skin.DecalReceiverMask = (1u << 1u);
            skin.ActiveBoneCount = 1u;
            skin.BoneMatrices = { glm::mat4(1.0f) };
            skin.CurrPalette = { {} };
            skin.PrevPalette = { {} };
            RenderMaterialData sm{};
            sm.RHIMaterialAsset = recvMat;
            sm.AlbedoColor = recvMat->GetDesc().BaseColor;
            sm.Roughness = 0.38f;
            skin.SubmeshMaterials = { sm };
            f2.Skins.push_back(skin);

            RenderDecalVolume d1{};
            d1.EntityID = 211u;
            d1.StableUUID = 211ull;
            d1.MaterialPath = dRedPath.generic_string();
            d1.Priority = 1;
            d1.LayerMask = (1u << 1u);
            d1.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Roughness;
            d1.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
            d1.OverrideRoughness = true;
            d1.RoughnessOverride = 0.85f;
            d1.AffectStaticMeshes = true;
            d1.AffectSkeletalMeshes = true;
            d1.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.55f, 0.0f, -2.2f }) *
                                glm::scale(glm::mat4(1.0f), { 2.4f, 2.0f, 1.4f });
            d1.WorldToLocal = glm::inverse(d1.WorldTransform);
            d1.BoundsCenter = { -0.55f, 0.0f, -2.2f };
            d1.BoundsRadius = 2.0f;

            RenderDecalVolume d2 = d1;
            d2.EntityID = 212u;
            d2.StableUUID = 212ull;
            d2.MaterialPath = dBluePath.generic_string();
            d2.Priority = 5;
            d2.ChannelMask = DecalChannelMask::All;
            d2.NormalBlendMode = DecalNormalBlendMode::ReorientedNormalMapping;
            d2.OverrideRoughness = true;
            d2.RoughnessOverride = 0.18f;
            d2.OverrideMetallic = true;
            d2.MetallicOverride = 0.90f;
            d2.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.45f, 0.15f, -2.1f }) *
                                glm::scale(glm::mat4(1.0f), { 1.1f, 1.1f, 1.2f });
            d2.WorldToLocal = glm::inverse(d2.WorldTransform);
            d2.BoundsCenter = { -0.45f, 0.15f, -2.1f };
            d2.BoundsRadius = 1.4f;
            f2.Decals = { d1, d2 };

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.1f, 1.6f });
            cam.SetPerspective(55.0f, aspect, 0.1f, 100.0f);

            ViewRequest req{};
            req.Settings = Kite::TestSupport::MakeMinimalRenderSettings();
            req.Kind = RenderViewKind::Main;
            req.Width = opts.Width;
            req.Height = opts.Height;
            req.Camera = cam;
            req.CameraCut = true;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableBindlessMaterials = true;
            req.Settings.EnableShadows = false;
            req.Settings.EnableSkybox = false;
            req.Settings.EnableDecals = true;
            req.Settings.EnableTAA = false;
            req.ColorTarget = &col;
            req.DepthTarget = &dep;
            req.ViewTargets = vt;
            req.ProfilerFrameIndex = 20u;

            // 1. Canonical Vis render + tile occupancy + Vis vs Forward parity
            req.ProfilerFrameIndex += 1u;
            ok &= Check(svc.RenderView(f2, req).Success,
                        std::string(tag) + " M28_LayeredDecalsAndMasks canonical Vis render");

            std::vector<uint32_t> tileCounts, tileIndices;
            DecalOverflowTelemetry ovTele{};
            ok &= Check(renderer.ReadbackLastDecalTileCullForTest(tileCounts, tileIndices, ovTele) &&
                        ovTele.MaxTileDecalOccupancy <= 32u,
                        std::string(tag) + " M28_LayeredDecalsAndMasks tile occupancy <= 32");

            std::vector<uint32_t> visPx, fwdPx;
            ok &= Check(ReadbackRGBA8(device, col, visPx) && HasNonBlackPixel(visPx),
                        std::string(tag) + " M28_LayeredDecalsAndMasks Vis readback");
            ExportPNGIfRequested(opts, tag, "M28_LayeredDecalsAndMasks_vis", opts.Width, opts.Height, visPx);

            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.ProfilerFrameIndex += 1u;
            ok &= Check(svc.RenderView(f2, req).Success &&
                        ReadbackRGBA8(device, col, fwdPx) && HasNonBlackPixel(fwdPx),
                        std::string(tag) + " M28_LayeredDecalsAndMasks Forward readback");
            ExportPNGIfRequested(opts, tag, "M28_LayeredDecalsAndMasks_fwd", opts.Width, opts.Height, fwdPx);
            const double decalPsnr = ComputePSNR(visPx, fwdPx);
            std::cout << "[SCORECARD] backend=" << tag << " fixture=M28_LayeredDecalsAndMasks"
                      << " vis_vs_fwd_psnr=" << decalPsnr << " dB\n";
            ok &= Check(decalPsnr >= 40.0,
                        std::string(tag) + " M28_LayeredDecalsAndMasks Vis vs Forward PSNR >= 40.0 dB");

            // 2. Measure DecalBufferPass timing across warmed active-clock canonical frames
            //    (EnableSSR = true runs post-DecalBufferPass to sustain GPU boost clocks matching gameplay frames)
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.Settings.EnableSSR = true;
            req.ViewTargets = nullptr;
            const uint32_t decalWarmup = opts.Soak ? 48u : 6u;
            const uint32_t decalMeasured = opts.Soak ? 120u : std::max(4u, opts.Frames);
            std::vector<double> decalPassMs, cullMs, projMs;
            decalPassMs.reserve(decalMeasured);
            cullMs.reserve(decalMeasured);
            projMs.reserve(decalMeasured);
            for (uint32_t i = 0u; i < decalWarmup + decalMeasured; ++i) {
                req.CameraCut = (i == 0u);
                req.ProfilerFrameIndex += 1u;
                const RenderResult r = svc.RenderView(f2, req);
                ok &= Check(r.Success, std::string(tag) + " M28_LayeredDecalsAndMasks Visibility frame failed");
                if (i >= decalWarmup && renderer.IsLastGPUTimestampValid()) {
                    double dMs = 0.0, cMs = 0.0, pMs = 0.0;
                    for (const auto& p : renderer.GetLastGPUTimingFrame().Passes) {
                        if (p.Name == "DecalTileCull") {
                            cMs += p.Milliseconds;
                            dMs += p.Milliseconds;
                        } else if (p.Name == "DecalProject") {
                            pMs += p.Milliseconds;
                            dMs += p.Milliseconds;
                        }
                    }
                    decalPassMs.push_back(dMs);
                    cullMs.push_back(cMs);
                    projMs.push_back(pMs);
                }
            }
            const double decalP50 = Percentile(decalPassMs, 0.50);
            const double decalP95 = Percentile(decalPassMs, 0.95);
            std::cout << "[SCORECARD] backend=" << tag << " fixture=M28_LayeredDecalsAndMasks"
                      << " res=" << opts.Width << "x" << opts.Height
                      << " validation=" << (opts.Validation ? 1 : 0)
                      << " DecalBufferPass_p50_ms=" << decalP50
                      << " (TileCull=" << Percentile(cullMs, 0.50)
                      << ", Project=" << Percentile(projMs, 0.50) << ")"
                      << " p95_ms=" << decalP95 << "\n";
            req.CameraCut = true;
            renderer.RetireView(renderer.GetLastProductViewKeyForTest());
            req.Settings.EnableSSR = false;
            req.ViewTargets = vt;
            if (!opts.Validation && opts.Width == 1920u && opts.Height == 1080u) {
                ok &= Check(decalP50 <= 0.50,
                            std::string(tag) + " M28_LayeredDecalsAndMasks 1080p DecalBufferPass p50 <= 0.50 ms");
            }

            // Overflow clamping stress (40 overlapping decals)
            f2.Decals.clear();
            for (uint32_t i = 0u; i < 40u; ++i) {
                RenderDecalVolume ov = d2;
                ov.EntityID = 250u + i;
                ov.StableUUID = 250ull + i;
                ov.Priority = static_cast<int32_t>(i);
                f2.Decals.push_back(ov);
            }
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.ProfilerFrameIndex += 1u;
            ok &= Check(svc.RenderView(f2, req).Success,
                        std::string(tag) + " M28_LayeredDecalsAndMasks 40-decal overflow render");
            tileCounts.clear(); tileIndices.clear(); ovTele = {};
            ok &= Check(renderer.ReadbackLastDecalTileCullForTest(tileCounts, tileIndices, ovTele) &&
                        ovTele.TileOverflowCount > 0u &&
                        ovTele.MaxTileDecalOccupancy <= 32u,
                        std::string(tag) + " M28_LayeredDecalsAndMasks overflow deterministic clamping <= 32");
            renderer.RetireView(renderer.GetLastProductViewKeyForTest());
        }

        // =========================================================================
        // Fixture 3: M28_IntegratedSceneUnification + Steady-State Soak
        // =========================================================================
        {
            const std::filesystem::path intDecalPath = scratchDir / (std::string(tag) + "_accept_int_decal.kiteasset");
            WriteTextFile(intDecalPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.90, 0.28, 0.12, 1.0]\n"
                "  Roughness: 0.25\n"
                "  Metallic: 0.80\n");

            MaterialGraphDocument gOpaque = MakeExtendedGraph("M28_IntOpaque", 99001ull);
            SetPin(gOpaque, "BaseColor", MaterialValueType::Float3, { 0.25f, 0.65f, 0.35f });
            SetPin(gOpaque, "Roughness", MaterialValueType::Float, { 0.42f });
            MaterialGraphDocument gClearcoat = MakeExtendedGraph("M28_IntClearcoat", 99002ull);
            SetPin(gClearcoat, "BaseColor", MaterialValueType::Float3, { 0.80f, 0.20f, 0.22f });
            SetPin(gClearcoat, "Roughness", MaterialValueType::Float, { 0.16f });
            SetPin(gClearcoat, "ClearCoat", MaterialValueType::Float, { 0.85f });
            MaterialGraphDocument gCutout = MakeExtendedGraph("M28_IntCutout", 99003ull);
            gCutout.SurfaceType = "Cutout";
            SetPin(gCutout, "BaseColor", MaterialValueType::Float3, { 0.90f, 0.78f, 0.20f });
            SetPin(gCutout, "Opacity", MaterialValueType::Float, { 1.0f });
            MaterialGraphDocument gSSS = MakeExtendedGraph("M28_IntSSS", 99004ull);
            gSSS.ShadingModel = "Subsurface";
            gSSS.SurfaceType = "Subsurface";
            SetPin(gSSS, "BaseColor", MaterialValueType::Float3, { 0.95f, 0.50f, 0.45f });
            SetPin(gSSS, "SubsurfaceColor", MaterialValueType::Float3, { 0.95f, 0.25f, 0.20f });
            SetPin(gSSS, "SubsurfaceRadius", MaterialValueType::Float, { 0.6f });
            MaterialGraphDocument gWPO = BuildWPOGraph(99005ull);

            const std::string nOpaque = std::string(tag) + "_int_opaque.kiteasset";
            const std::string nCoat = std::string(tag) + "_int_coat.kiteasset";
            const std::string nCut = std::string(tag) + "_int_cut.kiteasset";
            const std::string nSSS = std::string(tag) + "_int_sss.kiteasset";
            const std::string nWPO = std::string(tag) + "_int_wpo.kiteasset";
            svc.PublishMaterialGraph(nOpaque, gOpaque);
            svc.PublishMaterialGraph(nCoat, gClearcoat);
            svc.PublishMaterialGraph(nCut, gCutout);
            svc.PublishMaterialGraph(nSSS, gSSS);
            svc.PublishMaterialGraph(nWPO, gWPO);

            RenderWorld f3{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.35f, 0.85f, 0.45f));
            sun.Intensity = 2.4f;
            sun.AmbientIntensity = 0.28f;
            sun.CastsShadows = false;
            f3.DirectionalLight = sun;

            auto addMG = [&](uint32_t id, const std::shared_ptr<RHI::RHIMesh>& m,
                             const std::shared_ptr<const RHI::RHIMeshView>& v,
                             const glm::mat4& xf, const std::string& path) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = static_cast<uint64_t>(id);
                inst.WorldTransform = xf;
                inst.PrevWorldTransform = xf;
                RenderMeshRecord meshRec{};
                meshRec.NativeMesh = m;
                meshRec.NativeView = v;
                RenderMaterialRecord matRec{};
                matRec.UseMaterialGraph = true;
                matRec.MaterialPath = path;
                f3.EmplaceMeshInstance(inst, meshRec, matRec);
            };

            addMG(301u, cube, cubeView, glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.95f, -3.2f }), { 7.0f, 0.2f, 7.0f }), nOpaque);
            addMG(302u, sphere, sphereView, glm::translate(glm::mat4(1.0f), { -1.6f, 0.0f, -3.2f }), nWPO);
            addMG(303u, sphere, sphereView, glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.2f }), nCoat);
            addMG(304u, cube, cubeView, glm::translate(glm::mat4(1.0f), { 1.6f, 0.0f, -3.2f }), nCut);
            addMG(305u, sphere, sphereView, glm::translate(glm::mat4(1.0f), { 0.8f, 1.3f, -3.8f }), nSSS);

            RenderReflectionProbe probe{};
            probe.EntityID = 350u;
            probe.StableUUID = 350ull;
            probe.Position = { 0.0f, 0.8f, -3.2f };
            probe.BoxExtents = { 10.0f, 6.0f, 10.0f };
            probe.DynamicCapture = true;
            probe.CaptureResolution = 128u;
            probe.StorageMode = ReflectionProbeStorageMode::Cubemap;
            f3.ReflectionProbes.push_back(probe);

            RenderPlanarReflector planar{};
            planar.EntityID = 351u;
            planar.StableUUID = 351ull;
            planar.Position = { 0.0f, -0.84f, -3.2f };
            planar.HalfExtents = { 3.5f, 3.5f };
            planar.ResolutionScale = 0.5f;
            planar.MaxRoughness = 0.55f;
            planar.Intensity = 1.0f;
            f3.PlanarReflectors.push_back(planar);

            RenderDecalVolume decal{};
            decal.EntityID = 360u;
            decal.StableUUID = 360ull;
            decal.MaterialPath = intDecalPath.generic_string();
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, -0.35f, -2.7f }) *
                                   glm::scale(glm::mat4(1.0f), { 3.2f, 1.8f, 2.2f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, -0.35f, -2.7f };
            decal.BoundsRadius = 2.8f;
            decal.ChannelMask = DecalChannelMask::All;
            decal.OverrideRoughness = true;
            decal.RoughnessOverride = 0.25f;
            decal.OverrideMetallic = true;
            decal.MetallicOverride = 0.80f;
            f3.Decals.push_back(decal);

            f3.Wind.Enabled = 1u;
            f3.Wind.GlobalDirAndSpeed = { 1.0f, 0.0f, 0.0f, 3.0f };

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.7f, 1.6f });
            cam.SetPerspective(55.0f, aspect, 0.1f, 100.0f);

            ViewRequest req{};
            req.Settings = Kite::TestSupport::MakeMinimalRenderSettings();
            req.Kind = RenderViewKind::Main;
            req.Width = opts.Width;
            req.Height = opts.Height;
            req.Camera = cam;
            req.CameraCut = true;
            req.ViewInstanceKey = 0x28901ull;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableBindlessMaterials = true;
            req.Settings.EnableShadows = false;
            req.Settings.EnableSkybox = false;
            req.Settings.EnableDecals = true;
            req.Settings.EnablePlanarReflections = true;
            req.Settings.EnableSSR = true;
            req.Settings.EnableTAA = false;
            req.ColorTarget = &col;
            req.DepthTarget = &dep;
            req.ViewTargets = nullptr; // Let RHISceneRenderer auto-build canonical ViewTargets matching Subsurface/SSR/Planar/TAA
            req.ProfilerFrameIndex = 100u;

            // Vis vs Forward deterministic parity
            std::vector<uint32_t> intVisPx, intFwdPx;
            ok &= Check(svc.RenderView(f3, req).Success &&
                        ReadbackRGBA8(device, col, intVisPx) && HasNonBlackPixel(intVisPx),
                        std::string(tag) + " M28_IntegratedSceneUnification Vis parity render");
            ExportPNGIfRequested(opts, tag, "M28_IntegratedSceneUnification_vis", opts.Width, opts.Height, intVisPx);

            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.ProfilerFrameIndex += 1u;
            ok &= Check(svc.RenderView(f3, req).Success &&
                        ReadbackRGBA8(device, col, intFwdPx) && HasNonBlackPixel(intFwdPx),
                        std::string(tag) + " M28_IntegratedSceneUnification Fwd parity render");
            ExportPNGIfRequested(opts, tag, "M28_IntegratedSceneUnification_fwd", opts.Width, opts.Height, intFwdPx);

            const double intPsnr = ComputePSNR(intVisPx, intFwdPx);
            std::cout << "[SCORECARD] backend=" << tag << " fixture=M28_IntegratedSceneUnification"
                      << " vis_vs_fwd_psnr=" << intPsnr << " dB\n";
            ok &= Check(intPsnr >= 40.0,
                        std::string(tag) + " M28_IntegratedSceneUnification Vis vs Forward PSNR >= 40.0 dB");

            // Switch to VisibilityIndexed + TAA + SSR + Planar for steady-state soak/telemetry loop
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.Settings.EnableTAA = true;

            const uint32_t warmup = opts.Soak ? 64u : 4u;
            const uint32_t measured = opts.Frames;
            std::vector<double> cpuSamples;
            std::vector<double> gpuSamples;
            std::map<std::string, std::vector<double>> passSamples;
            cpuSamples.reserve(measured);
            gpuSamples.reserve(measured);
            for (const char* passName : {
                     "VisBufferStage1Extract", "PreOpaqueReceiverPrep", "DecalTileCull", "DecalProject",
                     "OctahedralPrefilter", "VisMaterialEvaluate", "VisDeferredLighting",
                     "MotionVectorsVisComposite", "ForwardOpaque", "SSR", "PlanarReflection", "TAA" }) {
                passSamples[passName].reserve(measured);
            }

            uint64_t steadyBaseBytes = 0ull;
            uint64_t steadyBaseLogicalBytes = 0ull;
            for (uint32_t i = 0u; i < warmup + measured; ++i) {
                const float t = static_cast<float>(i) * (1.0f / 60.0f);
                const float orbit = 0.25f * std::sin(t * 1.2f);
                const glm::vec3 eye{ std::sin(orbit) * 1.6f, 0.7f, 1.6f };
                cam.SetViewMatrix(glm::lookAt(eye, { 0.0f, -0.2f, -3.2f }, { 0.0f, 1.0f, 0.0f }), eye);
                req.Camera = cam;
                req.CameraCut = (i == 0u);
                f3.PrevSceneTime = f3.SceneTime;
                f3.SceneTime = t;
                f3.Wind.WindSimTime = t;
                req.ProfilerFrameIndex += 1u;

                const auto c0 = std::chrono::steady_clock::now();
                const RenderResult r = svc.RenderView(f3, req);
                const auto c1 = std::chrono::steady_clock::now();
                ok &= Check(r.Success, std::string(tag) + " M28_IntegratedSceneUnification soak frame failed");

                if (i + 1u == warmup) {
                    device.WaitIdle();
                    const auto snap = MemoryTelemetryRegistry::Get().GetSnapshot();
                    steadyBaseBytes = snap.TotalPhysicalBytes;
                    steadyBaseLogicalBytes = snap.TotalLogicalBytes;
                } else if (i >= warmup) {
                    const uint32_t mIdx = i - warmup;
                    cpuSamples.push_back(std::chrono::duration<double, std::milli>(c1 - c0).count());
                    if (renderer.IsLastGPUTimestampValid()) {
                        gpuSamples.push_back(renderer.GetLastGPUTimestampMilliseconds());
                        for (const auto& p : renderer.GetLastGPUTimingFrame().Passes) {
                            auto& vec = passSamples[p.Name];
                            if (vec.capacity() < measured) vec.reserve(measured);
                            vec.push_back(p.Milliseconds);
                        }
                    }
                    if (opts.Soak && ((mIdx + 1u) % 100u == 0u || mIdx + 1u == measured)) {
                        std::cout << "[HEARTBEAT] " << tag << " soak frame "
                                  << (mIdx + 1u) << "/" << measured << "\n" << std::flush;
                    }
                }
            }

            device.WaitIdle();
            const auto finalSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
            const int64_t memDelta = static_cast<int64_t>(finalSnap.TotalPhysicalBytes) -
                                     static_cast<int64_t>(steadyBaseBytes);

            const auto transDiag = renderer.GetTransientDiagnostics();
            const auto transUnaliased = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHITransientUnaliased);
            const auto transAliased = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHITransientAliased);

            std::cout << "[SCORECARD] backend=" << tag << " fixture=M28_IntegratedSceneUnification"
                      << " res=" << opts.Width << "x" << opts.Height
                      << " frames=" << measured
                      << " validation=" << (opts.Validation ? 1 : 0)
                      << " cpu_p50_ms=" << Percentile(cpuSamples, 0.50)
                      << " cpu_p95_ms=" << Percentile(cpuSamples, 0.95)
                      << " gpu_p50_ms=" << Percentile(gpuSamples, 0.50)
                      << " gpu_p95_ms=" << Percentile(gpuSamples, 0.95)
                      << " mem_base_bytes=" << steadyBaseBytes
                      << " mem_final_bytes=" << finalSnap.TotalPhysicalBytes
                      << " mem_delta_bytes=" << memDelta
                      << " transient_uses_aliasing=" << (transDiag.UsesAliasing ? 1 : 0)
                      << " transient_unaliased_bytes=" << transDiag.NativeRequestedBytes
                      << " transient_estimated_plan_bytes=" << transDiag.EstimatedPlanBytes
                      << " transient_allocated_bytes=" << transDiag.AllocatedBackingBytes
                      << " transient_alias_events=" << transDiag.AliasEventCount
                      << " domain_unaliased_peak=" << transUnaliased.PeakBytes
                      << " domain_aliased_peak=" << transAliased.PeakBytes
                      << "\n";

            for (const auto& [name, vals] : passSamples) {
                if (vals.empty()) continue;
                std::cout << "[PASS_TIMING] backend=" << tag << " pass=" << name
                          << " samples=" << vals.size()
                          << " p50_ms=" << Percentile(vals, 0.50)
                          << " p95_ms=" << Percentile(vals, 0.95) << "\n";
            }

            if (opts.Soak) {
                ok &= Check(memDelta <= 0,
                            std::string(tag) + " M28 soak steady-state memDelta <= 0 (got " + std::to_string(memDelta) + ")");
            }
            std::vector<uint32_t> finalPx;
            ok &= Check(ReadbackRGBA8(device, col, finalPx) && HasNonBlackPixel(finalPx),
                        std::string(tag) + " M28_IntegratedSceneUnification final frame non-black");

            const uint64_t viewKey = renderer.GetLastProductViewKeyForTest();
            renderer.RetireView(viewKey);
            f3.Decals.clear();
            req.ViewInstanceKey = 0x28902ull;
            req.ProfilerFrameIndex += 1u;
            svc.RenderView(f3, req);
            device.WaitIdle();
            renderer.RetireView(renderer.GetLastProductViewKeyForTest());
            ok &= Check(renderer.GetDecalViewHistoryCountForTest() == 0u &&
                        renderer.GetDecalPendingRetiredLeaseCountForTest() == 0u,
                        std::string(tag) + " M28_IntegratedSceneUnification zero leaked view history / leases");

            svc.ClearPublishedMaterialGraph(nOpaque);
            svc.ClearPublishedMaterialGraph(nCoat);
            svc.ClearPublishedMaterialGraph(nCut);
            svc.ClearPublishedMaterialGraph(nSSS);
            svc.ClearPublishedMaterialGraph(nWPO);
            (void)steadyBaseLogicalBytes;
        }

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) opts.Frames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        else if (a == "--width" && i + 1 < argc) opts.Width = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
        else if (a == "--height" && i + 1 < argc) opts.Height = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
        else if (a == "--no-validation") opts.Validation = false;
        else if (a == "--soak") opts.Soak = true;
        else if (a == "--backend" && i + 1 < argc) opts.Backend = argv[++i];
        else if (a == "--export-captures" && i + 1 < argc) opts.ExportCapturesDir = argv[++i];
    }

    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::error_code ec;
    const std::filesystem::path scratch =
        std::filesystem::temp_directory_path(ec) / "kite_m28_acceptance_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    if (opts.Backend == "all" || opts.Backend == "d3d12") {
        ok &= RunBackend(Kite::RHI::RHIType::Direct3D12, opts, scratch);
    }
    if (opts.Backend == "all" || opts.Backend == "vulkan") {
        ok &= RunBackend(Kite::RHI::RHIType::Vulkan, opts, scratch);
    }

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28AcceptanceAndScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28AcceptanceAndScorecardTests PASSED\n";
    return 0;
}
