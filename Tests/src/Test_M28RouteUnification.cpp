#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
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

    void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << content;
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

    bool ReadbackRGBA8(Kite::RHI::RHIDevice& device,
                       const Kite::RHI::RHITexture& tex,
                       std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * 4ull;
        const uint64_t bytes = rowPitch * h;
        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M28RouteRB";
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

    void SetMasterPinDefault(Kite::MaterialGraphDocument& doc,
                             const char* pinName,
                             const Kite::MaterialValue& val) {
        for (auto& node : doc.Nodes) {
            if (node.Type == "PBRMasterOutput") {
                for (auto& pin : node.Inputs) {
                    if (pin.Name == pinName) {
                        pin.Default = val;
                    }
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

        MaterialGraphDocument doc = MakeExtendedGraph("M28_RouteWPO", identity);
        SetMasterPinDefault(doc, "BaseColor", makeVal(Type::Float3, { 0.28f, 0.72f, 0.90f }));
        SetMasterPinDefault(doc, "Roughness", makeVal(Type::Float, { 0.35f }));
        SetMasterPinDefault(doc, "Metallic", makeVal(Type::Float, { 0.25f }));

        uint64_t nextId = 10u;
        {
            MaterialGraphNode n{};
            n.ID = nextId++;
            n.Type = "Constant";
            n.Attributes.push_back({ "value", makeVal(Type::Float, { 0.18f }) });
            n.Outputs.push_back({ "value", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }
        {
            MaterialGraphNode n{};
            n.ID = nextId++;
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
        doc.Connections.push_back({ { 10u, "value" }, { 11u, "g" } });
        doc.Connections.push_back({ { 11u, "rgb" }, { doc.Nodes.front().ID, "WorldPositionOffset" } });
        return doc;
    }

    bool RunC28_07_1_MaterialRoutes(Kite::RHI::RHIDevice& device,
                                    Kite::RHISceneRenderer& renderer,
                                    const char* tag) {
        using namespace Kite;
        using Type = MaterialValueType;
        auto makeVal = [](Type t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };

        constexpr uint32_t kW = 192u;
        constexpr uint32_t kH = 192u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M28RouteMatCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M28RouteMatDep"))) {
            return Check(false, std::string(tag) + ": MaterialRoute render targets init failed.");
        }

        auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
        {
            RHI::RHIViewTargetDesc vt{};
            vt.Width = kW;
            vt.Height = kH;
            vt.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vt.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vt.Samples = 1u;
            vt.OwnPrimary = false;
            vt.EnableNormal = true;
            vt.EnableSubsurface = true;
            vt.UseTransientIntermediates = true;
            if (!viewTargets->Configure(vt, &col, &dep)) {
                return Check(false, std::string(tag) + ": MaterialRoute viewTargets configure failed.");
            }
        }

        MaterialGraphDocument gOpaque = MakeExtendedGraph("M28_OpaqueGraph", 9287101ull);
        SetMasterPinDefault(gOpaque, "BaseColor", makeVal(Type::Float3, { 0.85f, 0.30f, 0.20f }));
        SetMasterPinDefault(gOpaque, "Roughness", makeVal(Type::Float, { 0.25f }));
        SetMasterPinDefault(gOpaque, "Metallic", makeVal(Type::Float, { 0.85f }));

        MaterialGraphDocument gCutout = MakeExtendedGraph("M28_CutoutGraph", 9287102ull);
        gCutout.SurfaceType = "Cutout";
        SetMasterPinDefault(gCutout, "BaseColor", makeVal(Type::Float3, { 0.20f, 0.85f, 0.35f }));
        SetMasterPinDefault(gCutout, "Roughness", makeVal(Type::Float, { 0.45f }));
        SetMasterPinDefault(gCutout, "Opacity", makeVal(Type::Float, { 0.90f }));

        MaterialGraphDocument gWpo = BuildWPOGraph(9287103ull);

        MaterialGraphDocument gCoat = MakeExtendedGraph("M28_ClearcoatGraph", 9287104ull);
        SetMasterPinDefault(gCoat, "BaseColor", makeVal(Type::Float3, { 0.20f, 0.30f, 0.90f }));
        SetMasterPinDefault(gCoat, "Roughness", makeVal(Type::Float, { 0.40f }));
        SetMasterPinDefault(gCoat, "Clearcoat", makeVal(Type::Float, { 0.85f }));
        SetMasterPinDefault(gCoat, "CoatRoughness", makeVal(Type::Float, { 0.12f }));

        MaterialGraphDocument gSSS = MakeExtendedGraph("M28_SSSGraph", 9287105ull);
        SetMasterPinDefault(gSSS, "BaseColor", makeVal(Type::Float3, { 0.92f, 0.55f, 0.45f }));
        SetMasterPinDefault(gSSS, "Roughness", makeVal(Type::Float, { 0.50f }));
        SetMasterPinDefault(gSSS, "SubsurfaceColor", makeVal(Type::Float3, { 0.90f, 0.25f, 0.15f }));
        SetMasterPinDefault(gSSS, "SubsurfaceRadius", makeVal(Type::Float, { 1.25f }));

        MaterialGraphDocument gRefract = MakeExtendedGraph("M28_RefractiveGraph", 9287106ull);
        gRefract.SurfaceType = "Transparent";
        gRefract.DepthWrite = false;
        SetMasterPinDefault(gRefract, "BaseColor", makeVal(Type::Float3, { 0.70f, 0.92f, 1.0f }));
        SetMasterPinDefault(gRefract, "Roughness", makeVal(Type::Float, { 0.08f }));
        SetMasterPinDefault(gRefract, "Opacity", makeVal(Type::Float, { 0.35f }));
        SetMasterPinDefault(gRefract, "Transmission", makeVal(Type::Float, { 0.75f }));
        SetMasterPinDefault(gRefract, "IOR", makeVal(Type::Float, { 1.50f }));

        struct CacheGuard {
            CustomProgramCache& C;
            ~CacheGuard() {
                C.ClearPublishedMaterialGraph("m28_r_opaque.kiteasset");
                C.ClearPublishedMaterialGraph("m28_r_cutout.kiteasset");
                C.ClearPublishedMaterialGraph("m28_r_wpo.kiteasset");
                C.ClearPublishedMaterialGraph("m28_r_coat.kiteasset");
                C.ClearPublishedMaterialGraph("m28_r_sss.kiteasset");
                C.ClearPublishedMaterialGraph("m28_r_refract.kiteasset");
            }
        } cGuard{ renderer.GetCustomProgramCache() };

        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_opaque.kiteasset", gOpaque);
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_cutout.kiteasset", gCutout);
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_wpo.kiteasset", gWpo);
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_coat.kiteasset", gCoat);
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_sss.kiteasset", gSSS);
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m28_r_refract.kiteasset", gRefract);

        auto cube = RHI::RHIMesh::CreateCube(0.8f);
        auto sphere = RHI::RHIMesh::CreateSphere(0.55f, 24u, 16u);
        if (!cube || !sphere) return false;
        auto cubeView = cube->CaptureView();
        auto sphereView = sphere->CaptureView();

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.35f, 0.85f, 0.45f));
            sun.Color = { 1.0f, 0.98f, 0.95f };
            sun.Intensity = 2.4f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            auto addInst = [&](uint32_t id, const std::shared_ptr<RHI::RHIMesh>& m,
                               const std::shared_ptr<const RHI::RHIMeshView>& v,
                               const glm::vec3& pos, const char* matPath, float maxWpo = 0.0f) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = id;
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
                inst.PrevWorldTransform = inst.WorldTransform;
                inst.MaxWPOExtent = maxWpo;
                RenderMeshRecord meshRec{};
                meshRec.NativeMesh = m;
                meshRec.NativeView = v;
                RenderMaterialRecord matRec{};
                matRec.UseMaterialGraph = true;
                matRec.MaterialPath = matPath;
                world.EmplaceMeshInstance(inst, meshRec, matRec);
            };

            addInst(101u, sphere, sphereView, { -1.35f,  0.4f, -3.5f }, "m28_r_opaque.kiteasset");
            addInst(103u, cube,   cubeView,   {  1.35f,  0.4f, -3.5f }, "m28_r_wpo.kiteasset", 0.5f);
            addInst(104u, sphere, sphereView, { -0.70f, -0.7f, -3.5f }, "m28_r_coat.kiteasset");
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 1.4f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = false;
        settings.EnableSubsurfaceScattering = false;

        bool ok = true;

        // 1. VisibilityIndexed vs CPUForward parity for Opaque, WPO, Clearcoat MaterialGraphs
        std::vector<uint32_t> visPixels, fwdPixels;
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && ReadbackRGBA8(device, col, visPixels),
                    std::string(tag) + ": C28-07.1 VisibilityIndexed MaterialGraph render must succeed");
        const auto visStats = renderer.GetLastReceiverSurfaceStats();
        ok &= Check(visStats.EligibleVisDrawCount >= 3u &&
                    visStats.FallbackForwardDrawCount == 0u &&
                    visStats.MaterialGraphBindlessDrawCount >= 3u,
                    std::string(tag) + ": Opaque/WPO/Clearcoat graphs must stay on VisibilityBuffer with 0 Forward fallbacks");

        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && ReadbackRGBA8(device, col, fwdPixels),
                    std::string(tag) + ": C28-07.1 CPUForward MaterialGraph render must succeed");

        const double parityPsnr = ComputePSNR(fwdPixels, visPixels);
        std::cout << "[INFO] " << tag << " C28-07.1 MaterialGraph Vis vs Forward PSNR=" << parityPsnr << " dB\n";
        ok &= Check(parityPsnr >= 40.0,
                    std::string(tag) + ": MaterialGraph Visibility vs Forward parity must be >= 40.0 dB");

        // 2. Add Cutout, SSS & Transparent Refractive graphs -> verify ForwardOpaque + TransparentAndRefraction arbitration
        {
            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphereView;

            RenderMeshInstance cutInst{};
            cutInst.EntityID = 102u;
            cutInst.StableUUID = 102ull;
            cutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.4f, -3.5f });
            cutInst.PrevWorldTransform = cutInst.WorldTransform;
            RenderMaterialRecord cutMatRec{};
            cutMatRec.UseMaterialGraph = true;
            cutMatRec.MaterialPath = "m28_r_cutout.kiteasset";
            world.EmplaceMeshInstance(cutInst, cubeRec, cutMatRec);

            RenderMeshInstance sssInst{};
            sssInst.EntityID = 105u;
            sssInst.StableUUID = 105ull;
            sssInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.70f, -0.7f, -3.5f });
            sssInst.PrevWorldTransform = sssInst.WorldTransform;
            RenderMaterialRecord sssMatRec{};
            sssMatRec.UseMaterialGraph = true;
            sssMatRec.MaterialPath = "m28_r_sss.kiteasset";
            sssMatRec.SubsurfaceEnabled = true;
            sssMatRec.SubsurfaceColor = { 0.90f, 0.25f, 0.15f };
            sssMatRec.SubsurfaceRadius = 1.25f;
            world.EmplaceMeshInstance(sssInst, sphereRec, sssMatRec);

            RenderMeshInstance refInst{};
            refInst.EntityID = 106u;
            refInst.StableUUID = 106ull;
            refInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, -0.15f, -2.2f });
            refInst.PrevWorldTransform = refInst.WorldTransform;
            RenderMaterialRecord refMatRec{};
            refMatRec.UseMaterialGraph = true;
            refMatRec.MaterialPath = "m28_r_refract.kiteasset";
            world.EmplaceMeshInstance(refInst, sphereRec, refMatRec);
        }

        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableSubsurfaceScattering = true;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": C28-07.1 mixed VisBuffer + Forward SSS + Transparent Refraction must succeed");
        const auto mixStats = renderer.GetLastReceiverSurfaceStats();
        ok &= Check(mixStats.FallbackForwardDrawCount >= 1u,
                    std::string(tag) + ": SSS MaterialGraph must route cleanly via ForwardOpaquePass alongside VisBuffer");

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": C28-07.1 zero RHI validation errors allowed");
        return ok;
    }

    bool RunC28_07_2_PreviewAndSubCaptures(Kite::RHI::RHIDevice& device,
                                           Kite::RenderService& svc,
                                           Kite::RHISceneRenderer& renderer,
                                           const char* tag,
                                           const std::filesystem::path& scratchDir) {
        using namespace Kite;
        using Type = MaterialValueType;
        auto makeVal = [](Type t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };

        bool ok = true;

        // 1. ValidateDecalMaterialEligibility checks (backing MaterialGraphStudioPanel & AssetPreviewPanel diagnostics)
        MaterialGraphDocument gOpaque = MakeExtendedGraph("M28_StudioOpaque", 9287201ull);
        SetMasterPinDefault(gOpaque, "BaseColor", makeVal(Type::Float3, { 0.85f, 0.22f, 0.14f }));
        SetMasterPinDefault(gOpaque, "Roughness", makeVal(Type::Float, { 0.30f }));
        MaterialGraphDocument gIneligible = MakeExtendedGraph("M28_StudioSubsurface", 9287202ull);
        SetMasterPinDefault(gIneligible, "SubsurfaceColor", makeVal(Type::Float3, { 0.9f, 0.2f, 0.1f }));
        SetMasterPinDefault(gIneligible, "SubsurfaceRadius", makeVal(Type::Float, { 1.5f }));
        {
            DecalMaterialEligibility eligOk{}, eligBad{};
            MaterialGraphDiagnostic dOk{}, dBad{};
            ok &= Check(MaterialGraphHLSL::ValidateDecalMaterialEligibility(gOpaque, eligOk, &dOk) && eligOk.Eligible,
                        std::string(tag) + ": Opaque PBR MaterialGraph must report Eligible for decals");
            ok &= Check(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(gIneligible, eligBad, &dBad) || !eligBad.Eligible,
                        std::string(tag) + ": Subsurface MaterialGraph must report Ineligible for decals");
        }

        // 2. RenderService RenderViewKind::AssetPreview parity vs Main View & EffectiveRoute reporting
        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        RHI::RHITexture mainCol, mainDep, prevCol, prevDep;
        auto mkCol = [&](RHI::RHITexture& t, const char* name) {
            auto d = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, name);
            d.Usage = d.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            return t.Init(d);
        };
        if (!mkCol(mainCol, "M28MainCol") || !mkCol(prevCol, "M28PrevCol") ||
            !mainDep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M28MainDep")) ||
            !prevDep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M28PrevDep"))) {
            return Check(false, std::string(tag) + ": C28-07.2 target creation failed.");
        }

        auto mainVT = std::make_shared<RHI::RHIViewTargets>();
        auto prevVT = std::make_shared<RHI::RHIViewTargets>();
        {
            RHI::RHIViewTargetDesc vt{};
            vt.Width = kW;
            vt.Height = kH;
            vt.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vt.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vt.Samples = 1u;
            vt.HistoryCount = 2u;
            vt.OwnPrimary = false;
            vt.EnableNormal = true;
            vt.EnableVelocity = true;
            vt.UseTransientIntermediates = true;
            if (!mainVT->Configure(vt, &mainCol, &mainDep) || !prevVT->Configure(vt, &prevCol, &prevDep)) {
                return Check(false, std::string(tag) + ": ViewTargets configure failed.");
            }
        }

        const std::filesystem::path decalMatPath = scratchDir / "route_decal.kiteasset";
        WriteTextFile(decalMatPath,
            "MaterialAsset:\n"
            "  AlbedoColor: [0.95, 0.30, 0.10, 1.0]\n"
            "  Roughness: 0.35\n"
            "  Metallic: 0.80\n");

        auto sphere = RHI::RHIMesh::CreateSphere(0.7f, 24u, 16u);
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        if (!sphere || !cube) return false;
        auto sphereView = sphere->CaptureView();
        auto cubeView = cube->CaptureView();

        svc.PublishMaterialGraph("m28_preview_mat.kiteasset", gOpaque);

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.85f, 0.45f));
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.2f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphereView;
            RenderMaterialRecord previewMatRec{};
            previewMatRec.UseMaterialGraph = true;
            previewMatRec.MaterialPath = "m28_preview_mat.kiteasset";

            RenderMeshInstance floor{};
            floor.EntityID = 201u;
            floor.StableUUID = 201ull;
            floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.9f, -3.0f }), { 5.0f, 0.2f, 5.0f });
            floor.PrevWorldTransform = floor.WorldTransform;
            world.EmplaceMeshInstance(floor, cubeRec, previewMatRec);

            RenderMeshInstance ball{};
            ball.EntityID = 202u;
            ball.StableUUID = 202ull;
            ball.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -3.0f });
            ball.PrevWorldTransform = ball.WorldTransform;
            world.EmplaceMeshInstance(ball, sphereRec, previewMatRec);
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.1f, 0.8f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = true;
        settings.EnableTAA = true;

        ViewRequest mainReq{};
        mainReq.Kind = RenderViewKind::Main;
        mainReq.Width = kW;
        mainReq.Height = kH;
        mainReq.Camera = cam;
        mainReq.CameraCut = true;
        mainReq.Settings = settings;
        mainReq.ColorTarget = &mainCol;
        mainReq.DepthTarget = &mainDep;
        mainReq.ViewTargets = mainVT;

        ViewRequest prevReq = mainReq;
        prevReq.Kind = RenderViewKind::AssetPreview;
        prevReq.ColorTarget = &prevCol;
        prevReq.DepthTarget = &prevDep;
        prevReq.ViewTargets = prevVT;
        prevReq.Name = "StudioPreview";

        const RenderResult resMain = svc.RenderView(world, mainReq);
        const RenderResult resPrev = svc.RenderView(world, prevReq);
        ok &= Check(resMain.Success && resPrev.Success,
                    std::string(tag) + ": RenderService Main and AssetPreview views must succeed");
        ok &= Check(!resPrev.EffectiveRoute.EffectiveGeometryRoute.empty() &&
                    !resPrev.EffectiveRoute.ProbeStorageSummary.empty() &&
                    resPrev.EffectiveRoute.EffectiveGeometryRoute == resMain.EffectiveRoute.EffectiveGeometryRoute,
                    std::string(tag) + ": AssetPreview EffectiveRoute & ProbeStorageSummary must match Main view");

        std::vector<uint32_t> imgMain, imgPrev;
        ok &= ReadbackRGBA8(device, mainCol, imgMain) && ReadbackRGBA8(device, prevCol, imgPrev);
        const double prevPsnr = ComputePSNR(imgMain, imgPrev);
        ok &= Check(prevPsnr >= 40.0,
                    std::string(tag) + ": RenderViewKind::AssetPreview output must match Main Scene (PSNR >= 40 dB)");

        // 3. Probe & Planar Sub-Captures (`IsSubCapture = true`) & CaptureViewStateGuard isolation
        RenderDecalVolume decal{};
        decal.EntityID = 301u;
        decal.StableUUID = 301ull;
        decal.MaterialPath = decalMatPath.generic_string();
        decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, -0.75f, -3.0f }) *
                               glm::scale(glm::mat4(1.0f), { 2.0f, 0.8f, 2.0f });
        decal.WorldToLocal = glm::inverse(decal.WorldTransform);
        decal.BoundsCenter = { 0.0f, -0.75f, -3.0f };
        decal.BoundsRadius = 2.0f;
        world.Decals = { decal };

        RenderReflectionProbe probe{};
        probe.EntityID = 401u;
        probe.StableUUID = 401ull;
        probe.Shape = static_cast<int>(ProbeShape::Box);
        probe.Position = { 0.0f, 0.2f, -3.0f };
        probe.BoxExtents = { 6.0f, 6.0f, 6.0f };
        probe.CaptureResolution = 64u;
        probe.CaptureShadows = false;
        probe.DynamicCapture = true;
        probe.StorageMode = ReflectionProbeStorageMode::Cubemap;
        probe.WorldTransform = glm::translate(glm::mat4(1.0f), probe.Position);
        world.ReflectionProbes = { probe };

        RenderPlanarReflector planar{};
        planar.EntityID = 501u;
        planar.StableUUID = 501ull;
        planar.Position = { 0.0f, -0.8f, -3.0f };
        planar.Normal = { 0.0f, 1.0f, 0.0f };
        planar.Tangent = { 1.0f, 0.0f, 0.0f };
        planar.Bitangent = { 0.0f, 0.0f, 1.0f };
        planar.HalfExtents = { 3.0f, 3.0f };
        planar.ResolutionScale = 0.5f;
        planar.CaptureShadows = false;
        planar.CaptureSkybox = false;

        // Warm dynamic probe first so probe reflection contribution is steady before baseline comparison
        const auto capProbeWarm = renderer.CaptureDynamicReflectionProbe(world, probe, settings);
        ok &= Check(capProbeWarm.Success && capProbeWarm.PublishedGenerationID > 0u,
                    std::string(tag) + ": Warm dynamic probe capture must succeed");

        // Establish Main view state (jitter-0 baseline + warm decal history frame)
        renderer.RenderWorldView(world, cam, &mainCol, &mainDep, settings, nullptr, mainVT, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Main view baseline before sub-captures must succeed");
        std::vector<uint32_t> mainBeforeSubPx;
        ok &= ReadbackRGBA8(device, mainCol, mainBeforeSubPx);

        renderer.RenderWorldView(world, cam, &mainCol, &mainDep, settings, nullptr, mainVT, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Main view warm-up before sub-captures must succeed");

        const auto routeBeforeSub = renderer.GetLastEffectiveViewRoute();
        const size_t decalHistBeforeSub = renderer.GetDecalViewHistoryCountForTest();

        // Execute valid Dynamic Probe re-capture + valid Planar sub-capture
        renderer.InvalidateDynamicReflectionProbe(probe, "m28_route_subcapture_recapture");
        const auto capProbeOk = renderer.CaptureDynamicReflectionProbe(world, probe, settings);
        ok &= Check(capProbeOk.Success && capProbeOk.PublishedGenerationID > capProbeWarm.PublishedGenerationID,
                    std::string(tag) + ": Valid dynamic probe sub-capture must succeed");

        auto planarVT = std::make_shared<RHI::RHIViewTargets>();
        {
            RHI::RHIViewTargetDesc pvt{};
            pvt.Width = kW;
            pvt.Height = kH;
            pvt.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            pvt.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            pvt.Samples = 1u;
            pvt.OwnPrimary = true;
            pvt.EnablePlanarReflection = true;
            pvt.PlanarResolutionScale = 0.5f;
            ok &= Check(planarVT->Configure(pvt), std::string(tag) + ": Planar viewTargets configure must succeed");
        }
        const auto capPlanarOk = renderer.CapturePlanarReflectionToTargets(world, cam, planar, *planarVT, settings);
        ok &= Check(capPlanarOk.Success, std::string(tag) + ": Valid planar sub-capture must succeed");

        // Verify CaptureViewStateGuard restored Main effective route & untouched DecalViewHistories
        const auto routeAfterSub = renderer.GetLastEffectiveViewRoute();
        ok &= Check(routeAfterSub.GeometryRoute == routeBeforeSub.GeometryRoute &&
                    routeAfterSub.DecalRoute == routeBeforeSub.DecalRoute &&
                    routeAfterSub.ProbeStorageMode == routeBeforeSub.ProbeStorageMode,
                    std::string(tag) + ": CaptureViewStateGuard must preserve Main view effective route after sub-captures");
        ok &= Check(renderer.GetDecalViewHistoryCountForTest() == decalHistBeforeSub,
                    std::string(tag) + ": Sub-captures must NOT pollute or erase Main DecalViewHistories");

        // Forced failure captures -> complete-generation hold & zero corruption
        RenderWorld invalidWorld = world;
        invalidWorld.ErrorMessage = "forced_m28_capture_failure";
        const auto capProbeFail = renderer.CaptureDynamicReflectionProbe(invalidWorld, probe, settings);
        const auto stAfterFail = renderer.GetDynamicReflectionProbeStatus(probe);
        ok &= Check(!capProbeFail.Success &&
                    capProbeFail.PreservedPreviousGeneration &&
                    stAfterFail.has_value() &&
                    stAfterFail->ActiveGenerationID == capProbeOk.PublishedGenerationID,
                    std::string(tag) + ": Failed probe recapture must hold prior complete generation");

        const auto capPlanarFailNull = renderer.CapturePlanarReflection(world, cam, planar, nullptr, nullptr, settings);
        const auto capPlanarFailNoTarget = renderer.CapturePlanarReflectionToTargets(world, cam, planar, *mainVT, settings);
        ok &= Check(!capPlanarFailNull.Success && !capPlanarFailNoTarget.Success,
                    std::string(tag) + ": Planar sub-capture with missing/disabled targets must fail gracefully");

        // Decal edit must invalidate planar capture domain stamps (`CachedWorldMeshStamps`)
        const auto stampsBeforeDecalEdit = renderer.ComputePlanarCaptureDomainStamps(world, cam, planar, kW, kH, settings);
        world.Decals[0].TintColor = { 0.1f, 0.9f, 0.2f, 1.0f };
        world.Decals[0].Opacity = 0.65f;
        const auto stampsAfterDecalEdit = renderer.ComputePlanarCaptureDomainStamps(world, cam, planar, kW, kH, settings);
        ok &= Check(!(stampsBeforeDecalEdit == stampsAfterDecalEdit),
                    std::string(tag) + ": Decal edit must invalidate capture domain stamps");

        // Restore decal & confirm Main view remains intact (first a warm TAA frame, then clean jitter-0 comparison)
        world.Decals[0].TintColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        world.Decals[0].Opacity = 1.0f;
        renderer.RenderWorldView(world, cam, &mainCol, &mainDep, settings, nullptr, mainVT, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                    std::string(tag) + ": Main view TAA continuation after sub-captures must succeed");
        renderer.RenderWorldView(world, cam, &mainCol, &mainDep, settings, nullptr, mainVT, true);
        std::vector<uint32_t> mainAfterSubPx;
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                    ReadbackRGBA8(device, mainCol, mainAfterSubPx),
                    std::string(tag) + ": Main view after sub-captures must succeed");
        const double mainAfterPsnr = ComputePSNR(mainBeforeSubPx, mainAfterSubPx);
        std::cout << "[INFO] " << tag << " C28-07.2 Main View before vs after sub-captures PSNR=" << mainAfterPsnr << " dB\n";
        ok &= Check(mainAfterPsnr >= 45.0,
                    std::string(tag) + ": Main view rendering after sub-captures must stay uncorrupted");

        renderer.GetCustomProgramCache().ClearPublishedMaterialGraph("m28_preview_mat.kiteasset");
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": C28-07.2 zero RHI validation errors allowed");
        return ok;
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

        bool ok = true;
        ok &= RunC28_07_1_MaterialRoutes(device, renderer, tag);
        ok &= RunC28_07_2_PreviewAndSubCaptures(device, svc, renderer, tag, scratchDir);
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
        std::filesystem::temp_directory_path(ec) / "kite_m28_route_unification_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12, scratch);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan, scratch);

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28RouteUnificationTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28RouteUnificationTests PASSED\n";
    return 0;
}
