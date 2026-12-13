#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/DynamicMaterialInstance.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#ifdef KITE_HAS_EDITOR_UI
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/MaterialInstanceEditorPanel.hpp>
#endif

#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    MaterialValue MakeVal(MaterialValueType t, std::initializer_list<float> comps) {
        MaterialValue v{};
        v.Type = t;
        v.Components.assign(comps.begin(), comps.end());
        return v;
    }

    std::string ReadWholeFile(const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52AuthRT_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets/materials", ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    MaterialGraphDocument BuildSharedMasterGraph(const std::string& mpcVfs) {
        MaterialGraphDocument doc = MaterialGraph::Create("M_SharedParent");
        doc.Identity = 820100ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Parameters = {
            { "Tint", MakeVal(MaterialValueType::Float3, { 0.85f, 0.85f, 0.85f }), {} }
        };

        MaterialGraphNode tintNode{};
        tintNode.ID = 2u;
        tintNode.Type = "ParameterRef";
        tintNode.Attributes = { { "parameter", std::string("Tint"), {} } };
        tintNode.Outputs = { { "value", MaterialValueType::Float3, {} } };

        MaterialGraphNode mpcNode{};
        mpcNode.ID = 3u;
        mpcNode.Type = "CollectionParameter";
        mpcNode.Properties = {
            { "collectionPath", mpcVfs, {} },
            { "parameterName", std::string("GlobalMul"), {} },
            { "parameterKind", std::string("Vector"), {} },
            { "slotIndex", MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "parameterIndex", MakeVal(MaterialValueType::Float, { 0.0f }), {} }
        };
        mpcNode.Outputs = {
            { "value", MaterialValueType::Float, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "rgba", MaterialValueType::Float4, {} }
        };

        MaterialGraphNode mulNode{};
        mulNode.ID = 4u;
        mulNode.Type = "Multiply";
        mulNode.Inputs = {
            { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "b", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} }
        };
        mulNode.Outputs = { { "result", MaterialValueType::Float3, {} } };

        MaterialGraphNode roughConst{};
        roughConst.ID = 5u;
        roughConst.Type = "Constant";
        roughConst.Properties = { { "value", MakeVal(MaterialValueType::Float, { 0.55f }), {} } };
        roughConst.Outputs = { { "value", MaterialValueType::Float, {} } };

        doc.Nodes.push_back(std::move(tintNode));
        doc.Nodes.push_back(std::move(mpcNode));
        doc.Nodes.push_back(std::move(mulNode));
        doc.Nodes.push_back(std::move(roughConst));
        doc.Connections = {
            { { 2u, "value" }, { 4u, "a" } },
            { { 3u, "rgb" }, { 4u, "b" } },
            { { 4u, "result" }, { 1u, "BaseColor" } },
            { { 5u, "value" }, { 1u, "Roughness" } }
        };
        return doc;
    }

    bool ReadbackRGBA8(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const auto& align = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        auto alignUp = [](uint64_t v, uint64_t a) { return a ? ((v + a - 1ull) / a * a) : v; };
        const uint64_t rowPitch = alignUp(uint64_t(w) * 4ull, align.uploadBufferTextureRow);
        const uint64_t slicePitch = alignUp(rowPitch * h, align.uploadBufferTextureSlice);

        RHIBuffer rb;
        RHICommandBuffer cmd;
        RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHIMemoryLocation::HostReadback;
        bd.DebugName = "M52AuthRTReadback";
        if (!rb.Init(bd) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = static_cast<uint32_t>(rowPitch);
        layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        RHIResourceLayout curLayout = RHIResourceLayout::ShaderResource;
        if (const auto lease = device.GetResources().AcquireNative(tex.GetNative())) {
            if (const auto st = device.GetResources().GetTextureState(lease.GetHandle(), 0u, 0u, nri::PlaneBits::COLOR)) {
                if (st->layout == nri::Layout::COLOR_ATTACHMENT) curLayout = RHIResourceLayout::ColorAttachment;
                else if (st->layout == nri::Layout::COPY_SOURCE) curLayout = RHIResourceLayout::CopySource;
            }
        }
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, mapped + static_cast<size_t>(y) * rowPitch, size_t(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    std::array<uint8_t, 3> SamplePatch(const std::vector<uint32_t>& px, uint32_t w, uint32_t cx, uint32_t cy) {
        uint64_t r = 0, g = 0, b = 0, cnt = 0;
        for (uint32_t y = cy - 3u; y <= cy + 3u; ++y) {
            for (uint32_t x = cx - 3u; x <= cx + 3u; ++x) {
                const uint32_t p = px[static_cast<size_t>(y) * w + x];
                r += (p & 0xFFu);
                g += ((p >> 8u) & 0xFFu);
                b += ((p >> 16u) & 0xFFu);
                ++cnt;
            }
        }
        return { static_cast<uint8_t>(r / cnt), static_cast<uint8_t>(g / cnt), static_cast<uint8_t>(b / cnt) };
    }

    int MaxChannelDelta(const std::array<uint8_t, 3>& a, const std::array<uint8_t, 3>& b) {
        return std::max({ std::abs(int(a[0]) - int(b[0])),
                          std::abs(int(a[1]) - int(b[1])),
                          std::abs(int(a[2]) - int(b[2])) });
    }

    int MaxBufferDelta(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size()) return 255;
        int maxD = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            const int dr = std::abs(int(a[i] & 0xFFu) - int(b[i] & 0xFFu));
            const int dg = std::abs(int((a[i] >> 8u) & 0xFFu) - int((b[i] >> 8u) & 0xFFu));
            const int db = std::abs(int((a[i] >> 16u) & 0xFFu) - int((b[i] >> 16u) & 0xFFu));
            maxD = std::max({ maxD, dr, dg, db });
        }
        return maxD;
    }

    bool RunCPUAuthoringChecks() {
        bool ok = true;
        ScopedTempDir tmp("cpu");
        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        struct DirGuard {
            std::filesystem::path Prev;
            ~DirGuard() { FileSystem::SetAssetDirectory(Prev); }
        } dirGuard{ prevAssetDir };
        FileSystem::SetAssetDirectory(tmp.Root / "assets");

        MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("MPC_Global", 0u);
        mpc.Vectors.push_back({ "GlobalMul", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f) });
        const std::string mpcVfs = "materials/MPC_Global.kiteasset";
        ok &= Check(MaterialParameterCollectionCodec::Save(tmp.Root / "assets" / mpcVfs, mpc), "CPU Save MPC");
        auto& reg = MaterialParameterCollectionRegistry::Get();
        reg.Clear();
        ok &= Check(reg.RegisterOrLoad(mpcVfs), "CPU Register MPC");

        const MaterialGraphDocument masterDoc = BuildSharedMasterGraph(mpcVfs);
        const std::filesystem::path masterPath = tmp.Root / "assets/materials/M_SharedParent.kiteasset";
        ok &= Check(MaterialGraph::Save(masterPath, masterDoc), "CPU Save M_SharedParent");

        MaterialInstanceDocument instA = MaterialInstanceCodec::Create("MI_A", "materials/M_SharedParent.kiteasset", masterDoc.Identity);
        instA.Identity = 820201ull;
        instA.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float3, { 0.85f, 0.85f, 0.85f });
        MaterialInstanceDocument instB = MaterialInstanceCodec::Create("MI_B", "materials/M_SharedParent.kiteasset", masterDoc.Identity);
        instB.Identity = 820202ull;
        instB.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float3, { 0.85f, 0.85f, 0.85f });
        ok &= Check(MaterialInstanceCodec::Save(tmp.Root / "assets/materials/MI_A.kiteasset", instA) &&
                    MaterialInstanceCodec::Save(tmp.Root / "assets/materials/MI_B.kiteasset", instB),
                    "CPU Save MI_A and MI_B");

#ifdef KITE_HAS_EDITOR_UI
        MaterialGraphStudioPanel panel;
        ok &= Check(panel.OpenDocument(masterPath), "StudioPanel OpenDocument");
        ok &= Check(!panel.PinnedDependencies().empty(), "StudioPanel pins dependencies on open");
        ok &= Check(panel.StartPreviewingNode(2u, "value"), "StudioPanel StartPreviewingNode");
        const auto soloDoc = MaterialGraphStudioPanel::BuildNodePreviewDocument(panel.Session().Document(), 2u, "value");
        const bool hasSoloToEmission = std::any_of(soloDoc.Connections.begin(), soloDoc.Connections.end(),
            [](const MaterialGraphConnection& c) {
                return c.From.NodeID == 2u && c.From.Pin == "value" && c.To.NodeID == 1u && c.To.Pin == "Emission";
            });
        const bool onlyTargetIntoOutput = std::all_of(soloDoc.Connections.begin(), soloDoc.Connections.end(),
            [](const MaterialGraphConnection& c) {
                return c.To.NodeID != 1u || (c.From.NodeID == 2u && c.To.Pin == "Emission");
            });
        ok &= Check(hasSoloToEmission && onlyTargetIntoOutput,
                    "Solo node preview connects target node to master output");
        panel.StopPreviewingNode();
        ok &= Check(!panel.PreviewingNodeID().has_value(), "StopPreviewingNode clears solo state");
        ok &= Check(panel.Session().SetParameterDefault("Tint", MakeVal(MaterialValueType::Float3, { 0.2f, 0.8f, 0.3f })),
                    "StudioPanel edit param default");
        ok &= Check(panel.Session().Undo(), "StudioPanel Undo reverts param edit");
        ok &= Check(panel.Session().Redo(), "StudioPanel Redo reapplies param edit");
        panel.Shutdown();
        ok &= Check(panel.PinnedDependencies().empty(), "StudioPanel Shutdown releases pinned dependencies");
#endif
        reg.Clear();
        return ok;
    }

    bool RunBackendAuthoringRuntimeTests(RHIType backend, const char* tag) {
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        ScopedTempDir tmp(tag);
        struct FullGuard {
            std::filesystem::path PrevAsset;
            ~FullGuard() {
                FileSystem::SetAssetDirectory(PrevAsset);
                MaterialParameterCollectionRegistry::Get().Clear();
                if (RenderService::Get().IsInitialized()) {
                    if (RHIDevice::Get().IsNativeReady()) RHIDevice::Get().WaitIdle();
                    RenderService::Get().Shutdown();
                }
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().SetCompileEventCallback({});
                    RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } fullGuard{ prevAssetDir };

        FileSystem::SetAssetDirectory(tmp.Root / "assets");

        bool ok = true;
        const std::string mpcVfs = "materials/MPC_Global.kiteasset";
        MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("MPC_Global", 0u);
        mpc.Vectors.push_back({ "GlobalMul", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f) });
        ok &= Check(MaterialParameterCollectionCodec::Save(tmp.Root / "assets" / mpcVfs, mpc), std::string(tag) + ": Save MPC");

        auto& mpcReg = MaterialParameterCollectionRegistry::Get();
        mpcReg.Clear();
        ok &= Check(mpcReg.RegisterOrLoad(mpcVfs), std::string(tag) + ": RegisterOrLoad MPC");

        const MaterialGraphDocument masterDoc = BuildSharedMasterGraph(mpcVfs);
        const std::string masterVfs = "materials/M_SharedParent.kiteasset";
        const std::filesystem::path masterDiskPath = tmp.Root / "assets" / masterVfs;
        ok &= Check(MaterialGraph::Save(masterDiskPath, masterDoc), std::string(tag) + ": Save shared parent");

        const std::string instAVfs = "materials/MI_InstanceA.kiteasset";
        const std::string instBVfs = "materials/MI_InstanceB.kiteasset";
        MaterialInstanceDocument instA = MaterialInstanceCodec::Create("MI_InstanceA", masterVfs, masterDoc.Identity);
        instA.Identity = 820301ull;
        instA.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float3, { 0.85f, 0.85f, 0.85f });
        MaterialInstanceDocument instB = MaterialInstanceCodec::Create("MI_InstanceB", masterVfs, masterDoc.Identity);
        instB.Identity = 820302ull;
        instB.ScalarOverrides["Tint"] = MakeVal(MaterialValueType::Float3, { 0.85f, 0.85f, 0.85f });
        ok &= Check(MaterialInstanceCodec::Save(tmp.Root / "assets" / instAVfs, instA) &&
                    MaterialInstanceCodec::Save(tmp.Root / "assets" / instBVfs, instB),
                    std::string(tag) + ": Save MI_InstanceA & MI_InstanceB");

        const std::string masterBytesBefore = ReadWholeFile(masterDiskPath);
        const std::string instABytesBefore = ReadWholeFile(tmp.Root / "assets" / instAVfs);
        const std::string instBBytesBefore = ReadWholeFile(tmp.Root / "assets" / instBVfs);

        ok &= Check(RenderService::Get().Init(), std::string(tag) + ": RenderService::Init");
        ok &= Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init");

        std::atomic<uint64_t> nonCacheDXCCompiles{ 0ull };
        RHIShaderCompiler::Get().SetCompileEventCallback(
            [&](std::string_view, std::string_view, bool cacheHit) {
                if (!cacheHit) {
                    nonCacheDXCCompiles.fetch_add(1ull, std::memory_order_relaxed);
                }
            });

        if (!RHIBindlessRegistry::Get().IsInitialized()) {
            RHIBindlessRegistry::Get().InitWithDesc({});
        }
        const auto baselineBindless = RHIBindlessRegistry::Get().GetDiagnostics();

        {
            constexpr uint32_t kW = 160u, kH = 96u;
            RHITexture colorTex, depthTex;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M52AuthRTCol");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            ok &= Check(colorTex.Init(colDesc) &&
                        depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M52AuthRTDep")),
                        std::string(tag) + ": Render target init");

            PerspectiveCamera cam(45.0f, float(kW) / float(kH), 0.1f, 100.0f);
            const glm::vec3 eye{ 0.0f, 0.0f, 3.4f };
            cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            auto createPlayScene = [&]() {
                auto sc = std::make_shared<Scene>();
                Entity sunEnt = sc->CreateEntity("Sun");
                auto& dl = sunEnt.AddComponent<DirectionalLightComponent>();
                dl.DirectionMode = SunDirectionMode::AzimuthElevation;
                dl.Azimuth = 15.0f;
                dl.Elevation = 25.0f;
                dl.Color = glm::vec3(1.0f);
                dl.Intensity = 1.6f;
                dl.AmbientIntensity = 0.45f;
                dl.CastShadows = false;
                dl.AtmosphereSunLight = false;

                auto addSphere = [&](const char* name, float xPos, const std::string& matPath) {
                    Entity e = sc->CreateEntity(name);
                    auto& tc = e.GetComponent<TransformComponent>();
                    tc.Translation = glm::vec3(xPos, 0.0f, 0.0f);
                    tc.Scale = glm::vec3(0.55f);
                    auto& mi = e.AddComponent<MeshInstance3D>();
                    mi.AssetPath = "builtin://sphere";
                    mi.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                    auto& mc = e.AddComponent<MaterialComponent>();
                    mc.AssetPath = matPath;
                    mc.UseMaterialGraph = true;
                    return e;
                };
                addSphere("SphereA", -0.70f, instAVfs);
                addSphere("SphereB", +0.70f, instBVfs);
                return sc;
            };

            auto findEntityByTag = [](Scene& sc, std::string_view tag) -> Entity {
                auto view = sc.GetRegistry().view<TagComponent>();
                for (auto id : view) {
                    if (view.get<TagComponent>(id).Tag == tag) {
                        return Entity{ id, &sc };
                    }
                }
                return {};
            };

            auto editScene = createPlayScene();
            auto renderTwoSpheres = [&](Scene& sc, std::vector<uint32_t>& outPx) -> bool {
                SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
                settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                settings.EnableBindlessMaterials = true;
                settings.EnableClusteredLighting = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;

                ViewRequest req{};
                req.Kind = RenderViewKind::Main;
                req.Width = kW;
                req.Height = kH;
                req.Camera = cam;
                req.Settings = settings;
                req.ColorTarget = &colorTex;
                req.DepthTarget = &depthTex;
                req.Name = "M52AuthRTView";

                bool lastOk = false;
                for (int f = 0; f < 2; ++f) {
                    req.CameraCut = (f == 0);
                    RenderWorld rw{};
                    RenderService::ExtractViewWorld(sc, req, rw, true);
                    const auto res = RenderService::Get().RenderView(std::move(rw), req);
                    lastOk = res.Success;
                }
                if (!device.WaitIdle() || !lastOk) return false;
                return ReadbackRGBA8(device, colorTex, outPx);
            };

            auto projectCenter = [&](float xPos) -> std::pair<uint32_t, uint32_t> {
                const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(xPos, 0.0f, 0.0f, 1.0f);
                const float u = (clip.x / std::max(clip.w, 1e-6f)) * 0.5f + 0.5f;
                const float v = 0.5f - (clip.y / std::max(clip.w, 1e-6f)) * 0.5f;
                return {
                    static_cast<uint32_t>(std::clamp(u * float(kW), 4.0f, float(kW - 5u))),
                    static_cast<uint32_t>(std::clamp(v * float(kH), 4.0f, float(kH - 5u)))
                };
            };
            const auto [ax, ay] = projectCenter(-0.70f);
            const auto [bx, by] = projectCenter(+0.70f);

            // 1. Warmup render baseline (Edit scene snapshot)
            std::vector<uint32_t> pxBase, pxMid, pxMpc, pxReload;
            ok &= Check(renderTwoSpheres(*editScene, pxBase), std::string(tag) + ": Baseline render failed");
            const auto baseA = SamplePatch(pxBase, kW, ax, ay);
            const auto baseB = SamplePatch(pxBase, kW, bx, by);

            // Reset DXC compile counter after initial shared master warmup
            nonCacheDXCCompiles.store(0ull, std::memory_order_relaxed);
            if (auto* ren = RenderService::Get().GetSceneRendererForTest()) {
                ren->GetCustomProgramCache().ResetMaterialGraphCompileTelemetry();
            }

            // Simulate Play Mode on a copied scene so Play/Stop restores cleanly
            auto playScene = createPlayScene();
            Entity entA = findEntityByTag(*playScene, "SphereA");
            ok &= Check(static_cast<bool>(entA), std::string(tag) + ": Find SphereA");

            // 2. MID override on SphereA ONLY -> zero DXC recompiles, SphereA turns red, SphereB unchanged
            auto midA = DynamicMaterialInstance::Create(entA);
            ok &= Check(midA.IsValid() && midA.SetVector("Tint", glm::vec4(1.0f, 0.05f, 0.05f, 1.0f)),
                        std::string(tag) + ": MID SetVector failed");
            ok &= Check(renderTwoSpheres(*playScene, pxMid), std::string(tag) + ": MID render failed");
            const auto midPatchA = SamplePatch(pxMid, kW, ax, ay);
            const auto midPatchB = SamplePatch(pxMid, kW, bx, by);
            ok &= Check(MaxChannelDelta(baseA, midPatchA) >= 40 && midPatchA[0] > midPatchA[1] + 40,
                        std::string(tag) + ": MID changed SphereA to red");
            ok &= Check(MaxChannelDelta(baseB, midPatchB) <= 2,
                        std::string(tag) + ": MID kept sibling SphereB unchanged");

            // 3. MPC mutation -> zero DXC recompiles, BOTH SphereA and SphereB react!
            ok &= Check(mpcReg.SetVector(mpcVfs, "GlobalMul", glm::vec4(0.15f, 0.95f, 0.20f, 1.0f)),
                        std::string(tag) + ": MPC SetVector failed");
            ok &= Check(renderTwoSpheres(*playScene, pxMpc), std::string(tag) + ": MPC render failed");
            const auto mpcPatchA = SamplePatch(pxMpc, kW, ax, ay);
            const auto mpcPatchB = SamplePatch(pxMpc, kW, bx, by);
            ok &= Check(MaxChannelDelta(midPatchA, mpcPatchA) >= 25 &&
                        MaxChannelDelta(midPatchB, mpcPatchB) >= 35 &&
                        mpcPatchB[1] > mpcPatchB[0] + 35,
                        std::string(tag) + ": MPC drove both SphereA and SphereB");

            // 4. Play/Stop reset + reload from disk -> exact baseline restored, 0 DXC recompiles, disk files untouched
            playScene.reset();
            mpcReg.ResetOverridesToDefaults();
            ok &= Check(renderTwoSpheres(*editScene, pxReload), std::string(tag) + ": Post Play/Stop reload render failed");
            const auto reloadA = SamplePatch(pxReload, kW, ax, ay);
            const auto reloadB = SamplePatch(pxReload, kW, bx, by);
            ok &= Check(MaxChannelDelta(baseA, reloadA) <= 2 && MaxChannelDelta(baseB, reloadB) <= 2,
                        std::string(tag) + ": Play/Stop reset restored baseline pixels for both instances");
            ok &= Check(ReadWholeFile(masterDiskPath) == masterBytesBefore &&
                        ReadWholeFile(tmp.Root / "assets" / instAVfs) == instABytesBefore &&
                        ReadWholeFile(tmp.Root / "assets" / instBVfs) == instBBytesBefore,
                        std::string(tag) + ": Runtime MID/MPC/Play-Stop left authored assets untouched on disk");

            ok &= Check(nonCacheDXCCompiles.load(std::memory_order_relaxed) == 0ull,
                        std::string(tag) + ": Zero scalar/vector DXC recompiles across MID, MPC, and Play/Stop");
            if (auto* ren = RenderService::Get().GetSceneRendererForTest()) {
                ok &= Check(ren->GetCustomProgramCache().GetMaterialGraphCompileCount() == 0ull,
                            std::string(tag) + ": CustomProgramCache performed 0 graph recompiles");
            }

            std::cout << "[INFO] " << tag << " MID+MPC+Reset: BaseA=(" << int(baseA[0]) << "," << int(baseA[1]) << "," << int(baseA[2])
                      << ") MidA=(" << int(midPatchA[0]) << "," << int(midPatchA[1]) << "," << int(midPatchA[2])
                      << ") MpcB=(" << int(mpcPatchB[0]) << "," << int(mpcPatchB[1]) << "," << int(mpcPatchB[2])
                      << ") ReloadA=(" << int(reloadA[0]) << "," << int(reloadA[1]) << "," << int(reloadA[2])
                      << ") dxcRecompiles=" << nonCacheDXCCompiles.load() << "\n";

#ifdef KITE_HAS_EDITOR_UI
            // 5. StudioPanel solo node preview + undo + dependency pin/release
            {
                MaterialGraphStudioPanel studio;
                studio.SetPreviewSize(128u, 128u);
                ok &= Check(studio.OpenDocument(masterDiskPath), std::string(tag) + ": Studio open M_SharedParent");
                ok &= Check(!studio.PinnedDependencies().empty(), std::string(tag) + ": Studio pinned dependencies");

                const RHI::RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;
                ok &= Check(studio.Apply(fmt), std::string(tag) + ": Studio initial Apply");
                ok &= Check(studio.RenderPreviewToTarget() && studio.GetPreviewColorTexture() != nullptr,
                            std::string(tag) + ": Studio initial preview render: " + studio.GetPreviewRenderDiagnostic());
                std::vector<uint32_t> studioBasePx, studioSoloPx, studioRestoredPx;
                ok &= Check(ReadbackRGBA8(device, *studio.GetPreviewColorTexture(), studioBasePx),
                            std::string(tag) + ": Readback Studio base preview");

                // Solo preview node #2 (Tint ParameterRef -> emitted on Emission)
                ok &= Check(studio.StartPreviewingNode(2u, "value"), std::string(tag) + ": StartPreviewingNode");
                studio.RequestAsyncCompile(true);
                studio.FlushAsyncCompile();
                ok &= Check(studio.RenderPreviewToTarget(), std::string(tag) + ": Studio solo preview render");
                ok &= Check(ReadbackRGBA8(device, *studio.GetPreviewColorTexture(), studioSoloPx),
                            std::string(tag) + ": Readback Studio solo preview");
                ok &= Check(MaxBufferDelta(studioBasePx, studioSoloPx) >= 20,
                            std::string(tag) + ": Solo node preview visually differs from lit preview (non-stale)");

                // Stop solo preview & verify exact restored baseline (no stale solo output)
                studio.StopPreviewingNode();
                studio.RequestAsyncCompile(true);
                studio.FlushAsyncCompile();
                ok &= Check(studio.RenderPreviewToTarget(), std::string(tag) + ": Studio restored preview render");
                ok &= Check(ReadbackRGBA8(device, *studio.GetPreviewColorTexture(), studioRestoredPx),
                            std::string(tag) + ": Readback Studio restored preview");
                ok &= Check(MaxBufferDelta(studioBasePx, studioRestoredPx) <= 4,
                            std::string(tag) + ": StopPreviewingNode restored baseline preview cleanly");

                // Exercise MaterialInstanceEditorPanel scalar edit + undo with 0 DXC recompiles
                MaterialInstanceEditorPanel instPanel;
                ok &= Check(instPanel.OpenFile(tmp.Root / "assets" / instAVfs), std::string(tag) + ": InstancePanel open MI_A");
                ok &= Check(!instPanel.PinnedDependencies().empty(), std::string(tag) + ": InstancePanel pinned deps on open");
                ok &= Check(instPanel.RenderPreviewToTarget() && instPanel.GetPreviewColorTexture() != nullptr,
                            std::string(tag) + ": InstancePanel initial warmup render");
                std::vector<uint32_t> instBasePx, instEditPx, instUndoPx;
                ok &= Check(ReadbackRGBA8(device, *instPanel.GetPreviewColorTexture(), instBasePx),
                            std::string(tag) + ": Readback InstancePanel base preview");

                const uint64_t dxcBeforeInstEdit = nonCacheDXCCompiles.load();
                ok &= Check(instPanel.SetScalarOverride("Tint", MakeVal(MaterialValueType::Float3, { 0.15f, 0.35f, 0.95f })),
                            std::string(tag) + ": InstancePanel SetScalarOverride");
                ok &= Check(instPanel.RenderPreviewToTarget(), std::string(tag) + ": InstancePanel render after scalar edit");
                ok &= Check(ReadbackRGBA8(device, *instPanel.GetPreviewColorTexture(), instEditPx),
                            std::string(tag) + ": Readback InstancePanel edited preview");
                ok &= Check(MaxBufferDelta(instBasePx, instEditPx) >= 20,
                            std::string(tag) + ": InstancePanel scalar edit visibly changed preview");
                ok &= Check(instPanel.Undo(), std::string(tag) + ": InstancePanel Undo");
                ok &= Check(instPanel.RenderPreviewToTarget(), std::string(tag) + ": InstancePanel render after Undo");
                ok &= Check(ReadbackRGBA8(device, *instPanel.GetPreviewColorTexture(), instUndoPx),
                            std::string(tag) + ": Readback InstancePanel undo preview");
                ok &= Check(MaxBufferDelta(instBasePx, instUndoPx) <= 4,
                            std::string(tag) + ": InstancePanel Undo restored baseline preview");
                ok &= Check(nonCacheDXCCompiles.load() == dxcBeforeInstEdit,
                            std::string(tag) + ": InstancePanel scalar edit & undo triggered 0 DXC recompiles");
                instPanel.Shutdown();
                ok &= Check(instPanel.PinnedDependencies().empty(), std::string(tag) + ": InstancePanel cleared pinned deps");

                device.WaitIdle();
                studio.PruneRetiredGenerations();
                ok &= Check(studio.PendingRetirementCount() == 0u,
                            std::string(tag) + ": Studio deferred retirements drained");
                studio.Shutdown();
                ok &= Check(studio.PinnedDependencies().empty(),
                            std::string(tag) + ": Studio Shutdown released pinned dependencies");
            }
#endif
        }

        // 6. Teardown scene + RenderService and verify ZERO leaked bindless slots
        device.WaitIdle();
        if (auto* ren = RenderService::Get().GetSceneRendererForTest()) {
            ren->GetCustomProgramCache().Clear();
        }
        RenderService::Get().Shutdown();
        device.WaitIdle();
        RHIBindlessRegistry::Get().FlushMaterialHeap();
        device.WaitIdle();
        RHIBindlessRegistry::Get().ReclaimRetiredSlots();

        const auto endBindless = RHIBindlessRegistry::Get().GetDiagnostics();
        std::cout << "[INFO] " << tag << " BindlessSlots Baseline=(mat=" << baselineBindless.ActiveMaterials
                  << ",param=" << baselineBindless.ActiveParamBlocks << ",tex2D=" << baselineBindless.ActiveTextures2D
                  << ") End=(mat=" << endBindless.ActiveMaterials << ",param=" << endBindless.ActiveParamBlocks
                  << ",tex2D=" << endBindless.ActiveTextures2D << ",pending=" << endBindless.DeferredPendingRetirements
                  << ",stale=" << endBindless.StaleHandleLookups << ",exhaust=" << endBindless.CapacityExhaustions << ")\n";

        ok &= Check(endBindless.StaleHandleLookups == 0u, std::string(tag) + ": Zero stale bindless lookups");
        ok &= Check(endBindless.CapacityExhaustions == 0u, std::string(tag) + ": Zero bindless capacity exhaustions");
        ok &= Check(endBindless.DeferredPendingRetirements == 0u, std::string(tag) + ": Zero pending bindless retirements after WaitIdle");
        ok &= Check(endBindless.ActiveMaterials <= baselineBindless.ActiveMaterials &&
                    endBindless.ActiveParamBlocks <= baselineBindless.ActiveParamBlocks &&
                    endBindless.ActiveTextures2D <= baselineBindless.ActiveTextures2D,
                    std::string(tag) + ": Zero leaked bindless material, param-block, or texture slots");

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--cpu-only") cpuOnly = true;
        else if (arg == "--gpu") gpuOnly = true;
    }

    bool ok = true;
    if (!gpuOnly) {
        ok &= RunCPUAuthoringChecks();
    }
    if (!cpuOnly) {
        ok &= RunBackendAuthoringRuntimeTests(RHIType::Direct3D12, "Direct3D12");
        ok &= RunBackendAuthoringRuntimeTests(RHIType::Vulkan, "Vulkan");
    }

    if (RHIShaderCompiler::Get().IsInitialized()) {
        RHIShaderCompiler::Get().Shutdown();
    }
    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
        JobSystem::Shutdown();
    }
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "M52AuthoringRuntimeTests FAILED\n";
        return 1;
    }
    std::cout << "M52AuthoringRuntimeTests PASSED\n";
    return 0;
}
