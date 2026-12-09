#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/SceneSerializer.hpp>
#include <Kite/UI/Canvas2D.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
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
        const uint64_t rowPitch = static_cast<uint64_t>(w) * 4ull;
        const uint64_t bytes = rowPitch * h;

        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M28CompatRB";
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

    bool HasNonBlackPixel(const std::vector<uint32_t>& pixels) {
        for (uint32_t p : pixels) {
            if ((p & 0x00FFFFFFu) != 0u) return true;
        }
        return false;
    }

    Kite::MaterialGraphDocument MakeOpaqueGraph(const char* name, uint64_t identity, const glm::vec3& albedo) {
        using namespace Kite;
        auto makeVal = [](MaterialValueType t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        for (auto& node : doc.Nodes) {
            if (node.Type == "PBRMasterOutput") {
                for (auto& pin : node.Inputs) {
                    if (pin.Name == "BaseColor") pin.Default = makeVal(MaterialValueType::Float3, { albedo.r, albedo.g, albedo.b });
                    else if (pin.Name == "Roughness") pin.Default = makeVal(MaterialValueType::Float, { 0.45f });
                    else if (pin.Name == "Metallic") pin.Default = makeVal(MaterialValueType::Float, { 0.10f });
                }
            }
        }
        return doc;
    }

    bool ConfigureColorDepthView(uint32_t width,
                                 uint32_t height,
                                 Kite::RHI::RHITexture& outCol,
                                 Kite::RHI::RHITexture& outDep,
                                 const std::shared_ptr<Kite::RHI::RHIViewTargets>& vt,
                                 uint8_t msaaSamples = 1u) {
        using namespace Kite;
        outCol.Shutdown();
        outDep.Shutdown();

        auto cDesc = RHI::RHITextureDesc::RenderTarget2D(width, height, RHI::RHITextureFormat::RGBA8_UNORM, "M28CompatColor");
        cDesc.Usage = cDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;

        auto dDesc = RHI::RHITextureDesc::DepthStencil2D(width, height, RHI::RHITextureFormat::D32_FLOAT, "M28CompatDepth");
        if (!outCol.Init(cDesc) || !outDep.Init(dDesc)) return false;

        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = width;
        vtd.Height = height;
        vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        vtd.Samples = msaaSamples;
        vtd.HistoryCount = 2u;
        vtd.OwnPrimary = false;
        vtd.EnableNormal = true;
        vtd.EnableVelocity = true;
        vtd.UseTransientIntermediates = true;
        return vt->Configure(vtd, &outCol, &outDep);
    }

    bool RunC28_08_1_PersistenceCPU(const std::filesystem::path& scratchDir) {
        using namespace Kite;
        bool ok = true;

        Scene srcScene;
        Entity receiver = srcScene.CreateEntity("M28_Receiver");
        srcScene.SetEntityLayer(receiver, 2u);
        auto& mcRecv = receiver.AddComponent<MeshInstance3D>();
        mcRecv.AssetPath = "Assets/Meshes/compat_receiver.gltf";
        mcRecv.ReceiveDecals = true;
        mcRecv.DecalReceiverMask = 0x5u;
        mcRecv.Color1 = { 0.8f, 0.7f, 0.6f, 1.0f };

        Entity nonReceiver = srcScene.CreateEntity("M28_NonReceiver");
        auto& mcNonRecv = nonReceiver.AddComponent<MeshInstance3D>();
        mcNonRecv.ReceiveDecals = false;
        mcNonRecv.DecalReceiverMask = 0u;

        Entity decalEnt = srcScene.CreateEntity("M28_Decal");
        srcScene.SetParent(decalEnt, receiver, false);
        auto& decal = decalEnt.AddComponent<DecalVolumeComponent>();
        decal.Enabled = true;
        decal.MaterialHandle = UUID(0x1122334455667788ull);
        decal.MaterialPath = "Assets/Materials/m28_roundtrip_decal.kiteasset";
        decal.BoxExtents = { 2.5f, 1.25f, 3.0f };
        decal.Priority = 7;
        decal.SortOrder = 3;
        decal.LayerMask = 0x5u;
        decal.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Normal | DecalChannelMask::Metallic;
        decal.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
        decal.OverrideRoughness = true;
        decal.RoughnessOverride = 0.22f;
        decal.OverrideMetallic = true;
        decal.MetallicOverride = 0.88f;
        decal.NormalStrength = 1.4f;
        decal.AffectStaticMeshes = true;
        decal.AffectSkeletalMeshes = false;
        decal.BindingDiagnostic = "transient_do_not_serialize";

        Entity probeEnt = srcScene.CreateEntity("M28_Probe");
        srcScene.SetParent(probeEnt, receiver, false);
        auto& probe = probeEnt.AddComponent<ReflectionProbeComponent>();
        probe.Enabled = true;
        probe.Shape = ProbeShape::Box;
        probe.BoxExtents = { 12.0f, 8.0f, 12.0f };
        probe.Intensity = 1.35f;
        probe.StorageMode = ReflectionProbeStorageMode::Octahedral;
        probe.CaptureResolution = 128u;
        probe.DynamicCapture = true;
        probe.BlendDistance = 1.5f;

        // 1. SceneSerializer round-trip
        SceneSerializer ser(&srcScene);
        const std::string sceneData = ser.SerializeToString();
        ok &= Check(!sceneData.empty(), "C28-08.1 SceneSerializer::SerializeToString non-empty");

        Scene dstScene;
        SceneSerializer dstSer(&dstScene);
        ok &= Check(dstSer.DeserializeFromString(sceneData), "C28-08.1 SceneSerializer::DeserializeFromString");

        Entity dstRecv = dstScene.GetEntityByUUID(receiver.GetUUID());
        Entity dstNonRecv = dstScene.GetEntityByUUID(nonReceiver.GetUUID());
        Entity dstDecal = dstScene.GetEntityByUUID(decalEnt.GetUUID());
        Entity dstProbe = dstScene.GetEntityByUUID(probeEnt.GetUUID());
        ok &= Check(dstRecv && dstNonRecv && dstDecal && dstProbe, "C28-08.1 round-trip entities resolved");
        if (ok) {
            ok &= Check(dstScene.GetEntityLayer(dstRecv) == 2u, "C28-08.1 LayerComponent round-trip");
            const auto& dMcR = dstRecv.GetComponent<MeshInstance3D>();
            const auto& dMcNR = dstNonRecv.GetComponent<MeshInstance3D>();
            ok &= Check(dMcR.ReceiveDecals && dMcR.DecalReceiverMask == 0x5u,
                        "C28-08.1 MeshInstance3D decal receiver fields preserved");
            ok &= Check(!dMcNR.ReceiveDecals && dMcNR.DecalReceiverMask == 0u,
                        "C28-08.1 non-receiver MeshInstance3D preserved");

            const auto& dDec = dstDecal.GetComponent<DecalVolumeComponent>();
            ok &= Check(dDec.AuthoredEquals(decal), "C28-08.1 DecalVolumeComponent AuthoredEquals after scene round-trip");
            ok &= Check(dDec.BindingDiagnostic.empty(), "C28-08.1 BindingDiagnostic omitted during serialization");

            const auto& dPrb = dstProbe.GetComponent<ReflectionProbeComponent>();
            ok &= Check(dPrb.StorageMode == ReflectionProbeStorageMode::Octahedral &&
                        dPrb.CaptureResolution == 128u &&
                        dPrb.DynamicCapture &&
                        std::abs(dPrb.BlendDistance - 1.5f) < 1e-4f &&
                        std::abs(dPrb.Intensity - 1.35f) < 1e-4f,
                        "C28-08.1 ReflectionProbeComponent round-trip");
        }

        // 2. PrefabSerializer round-trip
        const std::filesystem::path prefabPath = scratchDir / "m28_compat_roundtrip.kiteasset";
        std::string prefabErr;
        ok &= Check(PrefabSerializer::Serialize(prefabPath, receiver, nullptr, nullptr, &prefabErr),
                    "C28-08.1 PrefabSerializer::Serialize: " + prefabErr);
        Scene prefabScene;
        Entity instRoot = PrefabSerializer::Deserialize(prefabPath, &prefabScene, nullptr, glm::vec3(0.0f), nullptr, &prefabErr);
        ok &= Check(static_cast<bool>(instRoot), "C28-08.1 PrefabSerializer::Deserialize: " + prefabErr);
        if (instRoot) {
            bool foundDecal = false;
            bool foundProbe = false;
            auto decalView = prefabScene.GetRegistry().view<DecalVolumeComponent>();
            for (auto e : decalView) {
                const auto& pd = decalView.get<DecalVolumeComponent>(e);
                ok &= Check(pd.AuthoredEquals(decal), "C28-08.1 Prefab DecalVolumeComponent AuthoredEquals");
                foundDecal = true;
            }
            auto probeView = prefabScene.GetRegistry().view<ReflectionProbeComponent>();
            for (auto e : probeView) {
                const auto& pp = probeView.get<ReflectionProbeComponent>(e);
                ok &= Check(pp.StorageMode == ReflectionProbeStorageMode::Octahedral && pp.CaptureResolution == 128u,
                            "C28-08.1 Prefab ReflectionProbeComponent StorageMode/Resolution preserved");
                foundProbe = true;
            }
            ok &= Check(foundDecal && foundProbe, "C28-08.1 Prefab instantiated decal and probe children");
        }

        // 3. MaterialGraph .kiteasset round-trip
        MaterialGraphDocument gDoc = MakeOpaqueGraph("M28_Compat_Mat", 88081ull, { 0.45f, 0.55f, 0.65f });
        MaterialGraphIR ir1{}, ir2{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialGraph::Validate(gDoc, ir1, &diag), "C28-08.1 MaterialGraph::Validate(orig)");
        const std::filesystem::path matPath = scratchDir / "m28_roundtrip_graph.kiteasset";
        ok &= Check(MaterialGraph::Save(matPath, gDoc, &diag), "C28-08.1 MaterialGraph::Save");
        MaterialGraphDocument gLoaded{};
        ok &= Check(MaterialGraph::Load(matPath, gLoaded, &diag), "C28-08.1 MaterialGraph::Load");
        ok &= Check(MaterialGraph::Validate(gLoaded, ir2, &diag), "C28-08.1 MaterialGraph::Validate(loaded)");
        ok &= Check(ir1.SemanticKey == ir2.SemanticKey && gDoc.SurfaceType == gLoaded.SurfaceType,
                    "C28-08.1 MaterialGraph SemanticKey & SurfaceType preserved across round-trip");

        if (ok) {
            std::cout << "[INFO] C28-08.1 Persistence round-trip (Scene/Prefab/MaterialGraph) PASS\n";
        }
        return ok;
    }

    bool RunC28_08_1_CompatCanvasAndTelemetry(Kite::RHI::RHIDevice& device,
                                              Kite::RenderService& svc,
                                              Kite::RHISceneRenderer& renderer,
                                              const char* tag,
                                              const std::filesystem::path& scratchDir) {
        using namespace Kite;
        bool ok = true;
        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;

        RHI::RHITexture mainCol, mainDep, hudTex;
        auto mainVT = std::make_shared<RHI::RHIViewTargets>();
        if (!ConfigureColorDepthView(kW, kH, mainCol, mainDep, mainVT, 1u)) {
            return Check(false, std::string(tag) + ": ConfigureColorDepthView failed.");
        }
        {
            auto hDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M28CompatCanvasHUD");
            hDesc.Usage = hDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!hudTex.Init(hDesc)) {
                return Check(false, std::string(tag) + ": Canvas HUD texture init failed.");
            }
        }

        const std::filesystem::path decalMatPath = scratchDir / (std::string(tag) + "_compat_decal.kiteasset");
        WriteTextFile(decalMatPath,
            "MaterialAsset:\n"
            "  AlbedoColor: [0.90, 0.25, 0.15, 1.0]\n"
            "  Roughness: 0.28\n"
            "  Metallic: 0.85\n");

        const std::string mgName = std::string(tag) + "_compat_surface.kiteasset";
        svc.PublishMaterialGraph(mgName, MakeOpaqueGraph("M28CompatSurf", 88082ull, { 0.50f, 0.55f, 0.60f }));

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto sphere = RHI::RHIMesh::CreateSphere(0.7f, 24u, 16u);
        if (!cube || !sphere) return false;
        auto cubeView = cube->CaptureView();
        auto sphereView = sphere->CaptureView();

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.85f, 0.45f));
            sun.Intensity = 2.2f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMaterialRecord mgMatRec{};
            mgMatRec.UseMaterialGraph = true;
            mgMatRec.MaterialPath = mgName;

            RenderMeshInstance floor{};
            floor.EntityID = 301u;
            floor.StableUUID = 301ull;
            floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.9f, -3.0f }), { 5.0f, 0.2f, 5.0f });
            floor.PrevWorldTransform = floor.WorldTransform;
            floor.DecalReceiverMask = 0x5u;
            world.EmplaceMeshInstance(floor, cubeRec, mgMatRec);

            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphereView;

            RenderMeshInstance ball{};
            ball.EntityID = 302u;
            ball.StableUUID = 302ull;
            ball.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -3.0f });
            ball.PrevWorldTransform = ball.WorldTransform;
            ball.DecalReceiverMask = 0x5u;
            world.EmplaceMeshInstance(ball, sphereRec, mgMatRec);

            RenderReflectionProbe probe{};
            probe.EntityID = 303u;
            probe.StableUUID = 303ull;
            probe.Position = { 0.0f, 1.0f, -3.0f };
            probe.BoxExtents = { 8.0f, 6.0f, 8.0f };
            probe.Intensity = 1.0f;
            probe.DynamicCapture = false;
            probe.StorageMode = ReflectionProbeStorageMode::Cubemap;
            world.ReflectionProbes.push_back(probe);

            RenderDecalVolume decal{};
            decal.EntityID = 304u;
            decal.StableUUID = 304ull;
            decal.MaterialPath = decalMatPath.string();
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -2.5f }) *
                                   glm::scale(glm::mat4(1.0f), { 1.6f, 1.6f, 1.6f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, 0.1f, -2.5f };
            decal.BoundsRadius = 2.0f;
            decal.Priority = 4;
            decal.LayerMask = 0x5u;
            decal.ChannelMask = DecalChannelMask::All;
            decal.OverrideRoughness = true;
            decal.RoughnessOverride = 0.25f;
            decal.OverrideMetallic = true;
            decal.MetallicOverride = 0.85f;
            world.Decals.push_back(decal);

            world.Wind.Enabled = 1u;
            world.Wind.GlobalDirAndSpeed = { 1.0f, 0.0f, 0.0f, 2.5f };
            world.Wind.WindSimTime = 0.25f;
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.2f, 0.8f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = true;
        settings.EnableTAA = false;

        ViewRequest req{};
        req.Kind = RenderViewKind::Main;
        req.Width = kW;
        req.Height = kH;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings = settings;
        req.ColorTarget = &mainCol;
        req.DepthTarget = &mainDep;
        req.ViewTargets = mainVT;

        // 1. Visibility baseline (render 5 frames so GPU timestamp query ring resolves)
        RenderResult res{};
        for (uint32_t f = 0; f < 5u; ++f) {
            req.ProfilerFrameIndex = static_cast<uint64_t>(f + 1u);
            res = svc.RenderView(world, req);
            ok &= Check(res.Success, std::string(tag) + " C28-08.1 Visibility baseline failed");
        }
        std::vector<uint32_t> visPixels;
        ok &= Check(ReadbackRGBA8(device, mainCol, visPixels) && HasNonBlackPixel(visPixels),
                    std::string(tag) + " C28-08.1 Visibility readback non-black");
        ok &= Check(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                    std::string(tag) + " C28-08.1 Visibility route active");

        // M24 Telemetry check
        {
            ok &= Check(renderer.IsLastGPUTimestampValid(),
                        std::string(tag) + " C28-08.1 M24 GPU timestamps valid after warmup frames");
            const auto& timingFrame = renderer.GetLastGPUTimingFrame();
            ok &= Check(!timingFrame.Passes.empty(),
                        std::string(tag) + " C28-08.1 M24 GPUTimingFrame passes populated");
            bool sawDecalOrVisPass = false;
            for (const auto& pass : timingFrame.Passes) {
                if (pass.Name.find("Decal") != std::string::npos ||
                    pass.Name.find("Vis") != std::string::npos) {
                    sawDecalOrVisPass = true;
                }
            }
            ok &= Check(sawDecalOrVisPass,
                        std::string(tag) + " C28-08.1 M24 GPUTimingFrame includes Visibility/Decal pass");

            const auto memSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
            ok &= Check(memSnap.TotalPhysicalBytes > 0 && !memSnap.Domains.empty(),
                        std::string(tag) + " C28-08.1 MemoryTelemetryRegistry populated");
            std::cout << "[INFO] " << tag << " C28-08.1 M24 GPUTimingPasses=" << timingFrame.Passes.size()
                      << ", TotalPhysicalMB=" << (static_cast<double>(memSnap.TotalPhysicalBytes) / (1024.0 * 1024.0))
                      << "\n";
        }

        // 2. Forced CPUForward route parity
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        req.ProfilerFrameIndex = 6u;
        res = svc.RenderView(world, req);
        ok &= Check(res.Success &&
                    renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::CPUForward,
                    std::string(tag) + " C28-08.1 forced CPUForward route succeeded");
        std::vector<uint32_t> fwdPixels;
        ok &= Check(ReadbackRGBA8(device, mainCol, fwdPixels) && HasNonBlackPixel(fwdPixels),
                    std::string(tag) + " C28-08.1 CPUForward readback non-black");
        const double visVsFwdPsnr = ComputePSNR(visPixels, fwdPixels);
        std::cout << "[INFO] " << tag << " C28-08.1 Visibility vs CPUForward PSNR=" << visVsFwdPsnr << " dB\n";
        ok &= Check(visVsFwdPsnr >= 40.0,
                    std::string(tag) + " C28-08.1 CPUForward vs Visibility parity >= 40 dB");

        // 3. Forced CPUForward + BindlessTier=0 decal fallback diagnostic
        renderer.SetSimulateBindlessTierZeroForTest(true);
        req.ProfilerFrameIndex = 7u;
        res = svc.RenderView(world, req);
        const auto tier0Decision = renderer.GetLastEffectiveViewRoute();
        renderer.SetSimulateBindlessTierZeroForTest(false);
        ok &= Check(res.Success &&
                    tier0Decision.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface &&
                    !tier0Decision.DecalRouteReason.empty(),
                    std::string(tag) + " C28-08.1 BindlessTier=0 sets FallbackBaseSurface + reason");

        // 4. M18 Canvas2D & rt:// isolation
        {
            Canvas2D canvas;
            canvas.Init();
            canvas.BeginCanvas({ static_cast<float>(kW), static_cast<float>(kH) }, 1.0f);
            const uint32_t rtIdx = canvas.RegisterRuntimeTarget("rt://m28_scene_view");
            ok &= Check(rtIdx != 0u, std::string(tag) + " C28-08.1 Canvas2D rt:// registration valid");
            canvas.DrawImage({ 0.0f, 0.0f, 96.0f, 96.0f }, "rt://m28_scene_view", { 1.0f, 1.0f, 1.0f, 1.0f });
            UIStyle rectStyle{};
            rectStyle.BackgroundColor = { 0.15f, 0.85f, 0.35f, 1.0f };
            rectStyle.BorderColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            rectStyle.BorderWidth = 2.0f;
            canvas.DrawRect({ 80.0f, 80.0f, 96.0f, 96.0f }, rectStyle);
            canvas.EndCanvas();
            const bool hudOk = canvas.Submit(&hudTex, true, { 0.05f, 0.05f, 0.12f, 1.0f });
            ok &= Check(hudOk, std::string(tag) + " C28-08.1 Canvas2D::Submit offscreen succeeded");

            std::vector<uint32_t> hudPixels;
            ok &= Check(ReadbackRGBA8(device, hudTex, hudPixels) && HasNonBlackPixel(hudPixels),
                        std::string(tag) + " C28-08.1 Canvas2D HUD readback non-black");
            if (hudPixels.size() == static_cast<size_t>(kW) * kH) {
                const uint32_t centerPx = hudPixels[128u * kW + 128u];
                const uint32_t g = (centerPx >> 8u) & 0xFFu;
                ok &= Check(g > 150u, std::string(tag) + " C28-08.1 Canvas2D rect green channel rendered");
            }
            canvas.Shutdown();
        }

        // Re-render main Visibility view and verify zero Canvas2D state leakage
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        req.ProfilerFrameIndex = 8u;
        res = svc.RenderView(world, req);
        ok &= Check(res.Success, std::string(tag) + " C28-08.1 Post-Canvas2D 3D render succeeded");
        std::vector<uint32_t> postCanvasPixels;
        ok &= Check(ReadbackRGBA8(device, mainCol, postCanvasPixels),
                    std::string(tag) + " C28-08.1 Post-Canvas2D readback succeeded");
        const double canvasIsoPsnr = ComputePSNR(visPixels, postCanvasPixels);
        std::cout << "[INFO] " << tag << " C28-08.1 Main 3D pre vs post Canvas2D PSNR=" << canvasIsoPsnr << " dB\n";
        ok &= Check(canvasIsoPsnr >= 60.0,
                    std::string(tag) + " C28-08.1 Canvas2D/rt:// isolation preserves 3D output (>= 60 dB)");

        svc.ClearPublishedMaterialGraph(mgName);
        return ok;
    }

    bool RunC28_08_2_DowngradesAndLifecycle(Kite::RHI::RHIDevice& device,
                                            Kite::RenderService& svc,
                                            Kite::RHISceneRenderer& renderer,
                                            const char* tag,
                                            const std::filesystem::path& scratchDir) {
        using namespace Kite;
        bool ok = true;
        uint32_t curW = 256u;
        uint32_t curH = 256u;

        RHI::RHITexture mainCol, mainDep;
        auto mainVT = std::make_shared<RHI::RHIViewTargets>();
        if (!ConfigureColorDepthView(curW, curH, mainCol, mainDep, mainVT, 1u)) {
            return Check(false, std::string(tag) + ": C28-08.2 initial ConfigureColorDepthView failed.");
        }

        const std::filesystem::path hotDecalPath = scratchDir / (std::string(tag) + "_hot_decal.kiteasset");
        WriteTextFile(hotDecalPath,
            "MaterialAsset:\n"
            "  AlbedoColor: [0.92, 0.12, 0.08, 1.0]\n"
            "  Roughness: 0.30\n"
            "  Metallic: 0.05\n");

        const std::string mgName = std::string(tag) + "_lifecycle_surface.kiteasset";
        svc.PublishMaterialGraph(mgName, MakeOpaqueGraph("M28LifecycleSurf", 88083ull, { 0.55f, 0.55f, 0.55f }));

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto sphere = RHI::RHIMesh::CreateSphere(0.7f, 24u, 16u);
        if (!cube || !sphere) return false;
        auto cubeView = cube->CaptureView();
        auto sphereView = sphere->CaptureView();

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.85f, 0.45f));
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshRecord cubeRec{};
            cubeRec.NativeMesh = cube;
            cubeRec.NativeView = cubeView;
            RenderMaterialRecord mgMatRec{};
            mgMatRec.UseMaterialGraph = true;
            mgMatRec.MaterialPath = mgName;

            RenderMeshInstance floor{};
            floor.EntityID = 401u;
            floor.StableUUID = 401ull;
            floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.9f, -3.0f }), { 5.0f, 0.2f, 5.0f });
            floor.PrevWorldTransform = floor.WorldTransform;
            world.EmplaceMeshInstance(floor, cubeRec, mgMatRec);

            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphereView;

            RenderMeshInstance ball{};
            ball.EntityID = 402u;
            ball.StableUUID = 402ull;
            ball.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -3.0f });
            ball.PrevWorldTransform = ball.WorldTransform;
            world.EmplaceMeshInstance(ball, sphereRec, mgMatRec);

            RenderReflectionProbe probe{};
            probe.EntityID = 403u;
            probe.StableUUID = 403ull;
            probe.Position = { 0.0f, 1.0f, -3.0f };
            probe.BoxExtents = { 8.0f, 6.0f, 8.0f };
            probe.Intensity = 1.0f;
            probe.StorageMode = ReflectionProbeStorageMode::Cubemap;
            world.ReflectionProbes.push_back(probe);

            RenderDecalVolume decal{};
            decal.EntityID = 404u;
            decal.StableUUID = 404ull;
            decal.MaterialPath = hotDecalPath.string();
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -2.5f }) *
                                   glm::scale(glm::mat4(1.0f), { 1.8f, 1.8f, 1.8f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, 0.1f, -2.5f };
            decal.BoundsRadius = 2.2f;
            decal.ChannelMask = DecalChannelMask::All;
            world.Decals.push_back(decal);
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.2f, 0.8f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = true;
        settings.EnableTAA = false;
        settings.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;

        ViewRequest req{};
        req.Kind = RenderViewKind::Main;
        req.Width = curW;
        req.Height = curH;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings = settings;
        req.ColorTarget = &mainCol;
        req.DepthTarget = &mainDep;
        req.ViewTargets = mainVT;
        req.ProfilerFrameIndex = 20u;

        // 1. Capability downgrade sweep
        uint8_t curMsaa = 1u;
        auto stepDowngrade = [&](const char* label,
                                 GeometryVisibilityMode mode,
                                 uint8_t msaa,
                                 bool tier0,
                                 bool decals,
                                 ReflectionProbeStorageMode probeMode,
                                 EffectiveGeometryRoute expectedGeom,
                                 EffectiveDecalRoute expectedDecal) {
            if (msaa != curMsaa) {
                if (!ConfigureColorDepthView(curW, curH, mainCol, mainDep, mainVT, msaa)) {
                    ok &= Check(false, std::string(tag) + " C28-08.2 downgrade VT configure failed: " + label);
                    return;
                }
                curMsaa = msaa;
                req.ColorTarget = &mainCol;
                req.DepthTarget = &mainDep;
            }
            req.Settings.GeometryRouteMode = mode;
            req.Settings.MSAASamples = msaa;
            req.Settings.EnableDecals = decals;
            req.Settings.ProbeStorageMode = probeMode;
            renderer.SetSimulateBindlessTierZeroForTest(tier0);
            req.ProfilerFrameIndex += 1u;
            const RenderResult res = svc.RenderView(world, req);
            const auto route = renderer.GetLastEffectiveViewRoute();
            renderer.SetSimulateBindlessTierZeroForTest(false);
            ok &= Check(res.Success &&
                        route.GeometryRoute == expectedGeom &&
                        route.DecalRoute == expectedDecal,
                        std::string(tag) + " C28-08.2 downgrade step '" + label + "'");
            std::vector<uint32_t> px;
            ok &= Check(ReadbackRGBA8(device, mainCol, px) && HasNonBlackPixel(px),
                        std::string(tag) + " C28-08.2 downgrade step '" + label + "' non-black output");
        };

        stepDowngrade("VisibilityIndexed",
                      GeometryVisibilityMode::VisibilityIndexed, 1u, false, true,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::VisibilityIndexedIndirect, EffectiveDecalRoute::NativeDBuffer);
        stepDowngrade("GPUIndirectLOD",
                      GeometryVisibilityMode::GPUIndirectLOD, 1u, false, true,
                      ReflectionProbeStorageMode::Octahedral,
                      EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD, EffectiveDecalRoute::NativeDBuffer);
        stepDowngrade("CPUForward",
                      GeometryVisibilityMode::CPUForward, 1u, false, true,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::CPUForward, EffectiveDecalRoute::NativeDBuffer);
        stepDowngrade("MSAA4_Downgrade",
                      GeometryVisibilityMode::VisibilityIndexed, 4u, false, true,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD, EffectiveDecalRoute::FallbackBaseSurface);
        stepDowngrade("BindlessTier0_Fallback",
                      GeometryVisibilityMode::VisibilityIndexed, 1u, true, true,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::VisibilityIndexedIndirect, EffectiveDecalRoute::FallbackBaseSurface);
        stepDowngrade("DecalsOff",
                      GeometryVisibilityMode::VisibilityIndexed, 1u, false, false,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::VisibilityIndexedIndirect, EffectiveDecalRoute::BypassedIdle);
        stepDowngrade("Restore_Visibility",
                      GeometryVisibilityMode::VisibilityIndexed, 1u, false, true,
                      ReflectionProbeStorageMode::Cubemap,
                      EffectiveGeometryRoute::VisibilityIndexedIndirect, EffectiveDecalRoute::NativeDBuffer);

        // 2. Live Material .kiteasset hot-reload (valid update + invalid/ineligible retention + missing inputs + >0->0 removal)
        {
            const uint32_t gen1 = renderer.GetDecalCachedMaterialGenerationForTest(hotDecalPath.string());
            std::vector<uint32_t> redPx;
            ok &= Check(gen1 >= 1u && ReadbackRGBA8(device, mainCol, redPx),
                        std::string(tag) + " C28-08.2 initial decal generation cached");

            // Valid overwrite with distinct color & file length + advanced timestamp
            std::error_code ec;
            WriteTextFile(hotDecalPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.08, 0.94, 0.14, 1.000]\n"
                "  Roughness: 0.180\n"
                "  Metallic: 0.250\n");
            std::filesystem::last_write_time(
                hotDecalPath, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(4), ec);

            req.ProfilerFrameIndex += 1u;
            RenderResult hotRes = svc.RenderView(world, req);
            const uint32_t gen2 = renderer.GetDecalCachedMaterialGenerationForTest(hotDecalPath.string());
            std::vector<uint32_t> greenPx;
            ok &= Check(hotRes.Success && gen2 > gen1 && ReadbackRGBA8(device, mainCol, greenPx),
                        std::string(tag) + " C28-08.2 valid hot-reload bumped generation (" +
                            std::to_string(gen1) + " -> " + std::to_string(gen2) + ")");
            const double reloadDiffPsnr = ComputePSNR(redPx, greenPx);
            ok &= Check(reloadDiffPsnr < 45.0,
                        std::string(tag) + " C28-08.2 hot-reload visibly updated pixel output (PSNR=" +
                            std::to_string(reloadDiffPsnr) + ")");

            // Invalid/ineligible edit (corrupt MaterialGraph syntax) must preserve prior complete generation
            WriteTextFile(hotDecalPath,
                "MaterialGraph:\n"
                "  Name: M28CorruptDecal\n"
                "  SurfaceType: Subsurface\n"
                "  Nodes: [\n");
            std::filesystem::last_write_time(
                hotDecalPath, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(8), ec);

            req.ProfilerFrameIndex += 1u;
            hotRes = svc.RenderView(world, req);
            const uint32_t gen3 = renderer.GetDecalCachedMaterialGenerationForTest(hotDecalPath.string());
            std::vector<uint32_t> heldPx;
            ok &= Check(hotRes.Success && gen3 == gen2 && ReadbackRGBA8(device, mainCol, heldPx),
                        std::string(tag) + " C28-08.2 invalid hot-reload preserved prior complete generation");
            const double heldPsnr = ComputePSNR(greenPx, heldPx);
            ok &= Check(heldPsnr >= 60.0,
                        std::string(tag) + " C28-08.2 invalid hot-reload held visual output (PSNR=" +
                            std::to_string(heldPsnr) + " dB)");

            // Missing decal material + missing probe cubemap fallback
            world.Decals.front().MaterialPath = (scratchDir / "missing_decal.kiteasset").string();
            world.ReflectionProbes.front().CubemapPath = (scratchDir / "missing_probe.hdr").string();
            req.ProfilerFrameIndex += 1u;
            RenderResult missRes = svc.RenderView(world, req);
            std::vector<uint32_t> missPx;
            ok &= Check(missRes.Success && ReadbackRGBA8(device, mainCol, missPx) && HasNonBlackPixel(missPx),
                        std::string(tag) + " C28-08.2 missing decal/probe inputs fall back cleanly");

            // >0 -> 0 last-decal removal
            world.ReflectionProbes.front().CubemapPath.clear();
            world.Decals.clear();
            for (int f = 0; f < 2; ++f) {
                req.ProfilerFrameIndex += 1u;
                RenderResult rmRes = svc.RenderView(world, req);
                ok &= Check(rmRes.Success &&
                            renderer.GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::BypassedIdle,
                            std::string(tag) + " C28-08.2 >0->0 decal removal bypassed cleanly");
            }
        }

        // Restore 1 valid decal for resize & RetireView checks
        {
            WriteTextFile(hotDecalPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.85, 0.35, 0.15, 1.0]\n"
                "  Roughness: 0.32\n"
                "  Metallic: 0.10\n");
            RenderDecalVolume decal{};
            decal.EntityID = 404u;
            decal.StableUUID = 404ull;
            decal.MaterialPath = hotDecalPath.string();
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -2.5f }) *
                                   glm::scale(glm::mat4(1.0f), { 1.8f, 1.8f, 1.8f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, 0.1f, -2.5f };
            decal.BoundsRadius = 2.2f;
            decal.ChannelMask = DecalChannelMask::All;
            world.Decals.push_back(decal);
        }

        // 3. Continuous viewport resize sweep
        const std::pair<uint32_t, uint32_t> resizeSteps[] = {
            { 512u, 288u }, { 128u, 128u }, { 384u, 216u }, { 256u, 256u }
        };
        for (const auto& [rw, rh] : resizeSteps) {
            curW = rw;
            curH = rh;
            if (!ConfigureColorDepthView(curW, curH, mainCol, mainDep, mainVT, 1u)) {
                return Check(false, std::string(tag) + " C28-08.2 resize ConfigureColorDepthView failed.");
            }
            cam.SetPerspective(55.0f, static_cast<float>(curW) / static_cast<float>(curH), 0.1f, 100.0f);
            req.Width = curW;
            req.Height = curH;
            req.Camera = cam;
            req.ColorTarget = &mainCol;
            req.DepthTarget = &mainDep;
            req.ProfilerFrameIndex += 1u;
            const RenderResult rRes = svc.RenderView(world, req);
            std::vector<uint32_t> rPx;
            ok &= Check(rRes.Success && ReadbackRGBA8(device, mainCol, rPx) && HasNonBlackPixel(rPx),
                        std::string(tag) + " C28-08.2 resize " + std::to_string(curW) + "x" + std::to_string(curH) + " PASS");
        }

        // 4. Multi-view RetireView(viewKey) & deferred lease cleanup
        {
            RHI::RHITexture col2, dep2;
            auto vt2 = std::make_shared<RHI::RHIViewTargets>();
            if (!ConfigureColorDepthView(256u, 256u, col2, dep2, vt2, 1u)) {
                return Check(false, std::string(tag) + " C28-08.2 view2 ConfigureColorDepthView failed.");
            }
            req.ViewInstanceKey = 0xA001ull;
            req.ProfilerFrameIndex += 1u;
            ok &= Check(svc.RenderView(world, req).Success, std::string(tag) + " C28-08.2 viewA render");
            const uint64_t keyA = renderer.GetLastProductViewKeyForTest();

            ViewRequest reqB = req;
            reqB.ViewInstanceKey = 0xB002ull;
            reqB.ColorTarget = &col2;
            reqB.DepthTarget = &dep2;
            reqB.ViewTargets = vt2;
            reqB.ProfilerFrameIndex = req.ProfilerFrameIndex + 1u;
            ok &= Check(svc.RenderView(world, reqB).Success, std::string(tag) + " C28-08.2 viewB render");
            const uint64_t keyB = renderer.GetLastProductViewKeyForTest();

            const size_t countBefore = renderer.GetDecalViewHistoryCountForTest();
            ok &= Check(keyA != keyB && countBefore >= 2u,
                        std::string(tag) + " C28-08.2 distinct ViewInstanceKey entries tracked (" +
                            std::to_string(countBefore) + ")");
            renderer.RetireView(keyB);
            const size_t countAfterB = renderer.GetDecalViewHistoryCountForTest();
            ok &= Check(countAfterB < countBefore,
                        std::string(tag) + " C28-08.2 RetireView(keyB) removed history (" +
                            std::to_string(countBefore) + " -> " + std::to_string(countAfterB) + ")");
            renderer.RetireView(keyA);
            const size_t countAfterA = renderer.GetDecalViewHistoryCountForTest();
            ok &= Check(countAfterA < countAfterB,
                        std::string(tag) + " C28-08.2 RetireView(keyA) removed history (" +
                            std::to_string(countAfterB) + " -> " + std::to_string(countAfterA) + ")");

            // Wait idle + 1 idle frame without decals to drain any pending retired decal material leases
            world.Decals.clear();
            device.WaitIdle();
            req.ViewInstanceKey = 0xA001ull;
            req.ProfilerFrameIndex = reqB.ProfilerFrameIndex + 1u;
            ok &= Check(svc.RenderView(world, req).Success, std::string(tag) + " C28-08.2 lease drain frame");
            device.WaitIdle();
            ok &= Check(renderer.GetDecalPendingRetiredLeaseCountForTest() == 0u,
                        std::string(tag) + " C28-08.2 zero pending retired decal material leases");
            renderer.RetireView(renderer.GetLastProductViewKeyForTest());
        }

        svc.ClearPublishedMaterialGraph(mgName);
        if (ok) {
            std::cout << "[INFO] " << tag << " C28-08.2 Downgrades, HotReload, Resize & RetireView PASS\n";
        }
        return ok;
    }

    bool RunBackendTests(Kite::RHI::RHIType backend, const std::filesystem::path& scratchDir) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        struct ShaderCompilerGuard {
            ~ShaderCompilerGuard() {
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } scGuard;

        bool ok = true;
        uint64_t epoch1 = 0u;
        {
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
            epoch1 = device.GetEpoch();
            struct DeviceGuard {
                ~DeviceGuard() {
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    RHI::RHIDevice::Get().Shutdown();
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

            ok &= RunC28_08_1_CompatCanvasAndTelemetry(device, svc, renderer, tag, scratchDir);
            ok &= RunC28_08_2_DowngradesAndLifecycle(device, svc, renderer, tag, scratchDir);
        }

        // C28-08.2 DeviceEpoch reset recovery (Epoch 2 on same backend)
        {
            auto& device = RHI::RHIDevice::Get();
            RHI::RHIDeviceDesc devDesc{};
            devDesc.PreferredBackend = backend;
            devDesc.AllowFallback = false;
            devDesc.Headless = true;
            devDesc.EnableValidation = true;
            if (!device.Init(devDesc)) {
                return Check(false, std::string(tag) + ": DeviceEpoch reset re-init failed.");
            }
            const uint64_t epoch2 = device.GetEpoch();
            ok &= Check(epoch2 > epoch1,
                        std::string(tag) + " C28-08.2 DeviceEpoch incremented (" +
                            std::to_string(epoch1) + " -> " + std::to_string(epoch2) + ")");
            struct DeviceGuard {
                ~DeviceGuard() {
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    RHI::RHIDevice::Get().Shutdown();
                }
            } dGuard;

            auto& svc = RenderService::Get();
            if (!svc.Init() || !svc.GetSceneRendererForTest()) {
                return Check(false, std::string(tag) + ": Epoch2 RenderService::Init failed.");
            }
            struct ServiceGuard {
                RHI::RHIDevice* Dev;
                RenderService* S;
                ~ServiceGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (S) S->Shutdown();
                }
            } sGuard{ &device, &svc };

            RHI::RHITexture resetCol, resetDep;
            auto resetVT = std::make_shared<RHI::RHIViewTargets>();
            ok &= Check(ConfigureColorDepthView(256u, 256u, resetCol, resetDep, resetVT, 1u),
                        std::string(tag) + " C28-08.2 Epoch2 target configure");

            const std::filesystem::path decalMatPath = scratchDir / (std::string(tag) + "_epoch2_decal.kiteasset");
            WriteTextFile(decalMatPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.25, 0.55, 0.92, 1.0]\n"
                "  Roughness: 0.25\n"
                "  Metallic: 0.70\n");

            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            auto sphere = RHI::RHIMesh::CreateSphere(0.7f, 20u, 12u);
            if (!cube || !sphere) return false;

            RenderWorld world{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.85f, 0.45f));
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshInstance ball{};
            ball.EntityID = 501u;
            ball.StableUUID = 501ull;
            ball.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -3.0f });
            ball.PrevWorldTransform = ball.WorldTransform;
            RenderMeshRecord sphereRec{};
            sphereRec.NativeMesh = sphere;
            sphereRec.NativeView = sphere->CaptureView();
            world.EmplaceMeshInstance(ball, sphereRec);

            RenderReflectionProbe probe{};
            probe.EntityID = 502u;
            probe.StableUUID = 502ull;
            probe.BoxExtents = { 8.0f, 6.0f, 8.0f };
            world.ReflectionProbes.push_back(probe);

            RenderDecalVolume decal{};
            decal.EntityID = 503u;
            decal.StableUUID = 503ull;
            decal.MaterialPath = decalMatPath.string();
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.1f, -2.5f }) *
                                   glm::scale(glm::mat4(1.0f), { 1.6f, 1.6f, 1.6f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, 0.1f, -2.5f };
            decal.BoundsRadius = 2.0f;
            world.Decals.push_back(decal);

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.2f, 0.8f });
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

            ViewRequest req{};
            req.Settings = Kite::TestSupport::MakeMinimalRenderSettings();
            req.Kind = RenderViewKind::Main;
            req.Width = 256u;
            req.Height = 256u;
            req.Camera = cam;
            req.CameraCut = true;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableBindlessMaterials = true;
            req.Settings.EnableShadows = false;
            req.Settings.EnableSkybox = false;
            req.Settings.EnableDecals = true;
            req.Settings.EnableTAA = false;
            req.ColorTarget = &resetCol;
            req.DepthTarget = &resetDep;
            req.ViewTargets = resetVT;

            for (uint32_t f = 0; f < 3u; ++f) {
                req.ProfilerFrameIndex = static_cast<uint64_t>(f + 1u);
                const RenderResult r = svc.RenderView(world, req);
                ok &= Check(r.Success, std::string(tag) + " C28-08.2 Epoch2 render frame " + std::to_string(f));
            }
            std::vector<uint32_t> ep2Px;
            ok &= Check(ReadbackRGBA8(device, resetCol, ep2Px) && HasNonBlackPixel(ep2Px) &&
                        svc.GetSceneRendererForTest()->GetLastEffectiveViewRoute().DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                        std::string(tag) + " C28-08.2 DeviceEpoch reset recovered NativeDBuffer rendering PASS");
            std::cout << "[INFO] " << tag << " C28-08.2 DeviceEpoch reset (" << epoch1 << " -> " << epoch2 << ") PASS\n";
        }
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
        std::filesystem::temp_directory_path(ec) / "kite_m28_compat_lifecycle_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    ok &= RunC28_08_1_PersistenceCPU(scratch);
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12, scratch);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan, scratch);

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28CompatAndLifecycleTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28CompatAndLifecycleTests PASSED\n";
    return 0;
}
