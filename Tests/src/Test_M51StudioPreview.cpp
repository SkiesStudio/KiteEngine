#include <Kite/Components.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/MaterialGeometryCapture.hpp>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <Kite/Entity.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#ifdef KITE_HAS_EDITOR_UI
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialInstanceEditorPanel.hpp>
#include <Kite/MaterialPreviewEnvironment.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#endif

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    std::filesystem::path gallery;
    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    float SRGBPixelLuma(uint32_t rgba) {
        const float r = static_cast<float>(rgba & 0xFFu) / 255.0f;
        const float g = static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f;
        const float b = static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f;
        return 0.2126f * r + 0.7152f * g + 0.0722f * b;
    }

    std::shared_ptr<RHITexture> UploadMipMappedRGBA8(RHIDevice& device,
                                                     uint32_t w,
                                                     uint32_t h,
                                                     const char* name,
                                                     std::vector<uint8_t> rgba) {
        auto tex = std::make_shared<RHITexture>();
        RHITextureDesc td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1u;
        td.ArrayLayers = 1u;
        td.SampleCount = 1u;
        td.Format = RHITextureFormat::RGBA8_UNORM;
        td.Usage = RHITextureUsage::ShaderResource;
        td.DebugName = name;
        if (!tex->Init(td) || !tex->IsValid() || !tex->GetSRV()) return nullptr;

        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = rgba.data();
        sub.sliceNum = 1u;
        sub.rowPitch = w * 4u;
        sub.slicePitch = w * h * 4u;
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = &sub;
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&up, 1, nullptr, 0) != nri::Result::SUCCESS) return nullptr;
        return tex;
    }

    template<typename Pixel>
    bool ReadbackColor(RHIDevice& device, RHITexture& tex, std::vector<Pixel>& outPixels,
                       RHIResourceLayout before = RHIResourceLayout::ColorAttachment) {
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const auto& align = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        auto alignUp = [](uint64_t v, uint64_t a) { return a ? ((v + a - 1ull) / a * a) : v; };
        const uint64_t rowPitch = alignUp(uint64_t(w) * sizeof(Pixel), align.uploadBufferTextureRow);
        const uint64_t slicePitch = alignUp(rowPitch * h, align.uploadBufferTextureSlice);

        RHIBuffer rb;
        RHICommandBuffer cmd;
        RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHIMemoryLocation::HostReadback;
        bd.DebugName = "M51StudioPreviewReadback";
        if (!rb.Init(bd) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = static_cast<uint32_t>(rowPitch);
        layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.TransitionTexture(tex.GetNative(), before, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, before);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(size_t(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + size_t(y) * w, mapped + size_t(y) * rowPitch, size_t(w) * sizeof(Pixel));
        }
        rb.Unmap();
        return true;
    }

    uint32_t CountSphereForeground(const std::vector<uint32_t>& px, uint32_t bgPx) {
        const float bgL = SRGBPixelLuma(bgPx);
        uint32_t cnt = 0u;
        for (uint32_t p : px) {
            const float l = SRGBPixelLuma(p);
            const int dr = std::abs(static_cast<int>(p & 255u) - static_cast<int>(bgPx & 255u));
            const int dg = std::abs(static_cast<int>((p >> 8u) & 255u) - static_cast<int>((bgPx >> 8u) & 255u));
            const int db = std::abs(static_cast<int>((p >> 16u) & 255u) - static_cast<int>((bgPx >> 16u) & 255u));
            if (std::abs(l - bgL) > 0.02f || (dr + dg + db) > 12) {
                ++cnt;
            }
        }
        return cnt;
    }

    bool RunCPUTests() {
        bool ok = true;
#ifdef KITE_HAS_EDITOR_UI
        MaterialPreviewLookDevConfig cfg{};
        {
            MaterialComponent source;
            source.UVScale = {3.f, 4.f};
            auto measured = cfg;
            measured.Mapping.Physical = true;
            std::vector<RHIVertex3D> vertices;
            std::vector<uint32_t> indices;
            const float side = BuiltinMeshes[4].Size;
            RHIMesh::GeneratePlane(side, side, 1, 1, vertices, indices);
            const auto plane = MaterialPreviewEnvironment::BuildEffectivePreviewMaterial(source, measured, PreviewMeshType::Plane);
            const float width = glm::distance(vertices[0].Position, vertices[1].Position);
            ok &= Check(std::abs(width / plane.UVScale.x - 0.85f) < .001f &&
                        plane.IsDynamicMaterialInstance && !source.IsDynamicMaterialInstance &&
                        plane.UVScale.x == plane.UVScale.y && source.UVScale == glm::vec2(3,4),
                        "Measured plane or source isolation failed");
            const auto& def = BuiltinMeshes[1];
            RHIMesh::GenerateSphere(def.Radius, def.Stacks, def.Segments, vertices, indices);
            const auto repeats = measured.Mapping.Repeats(PreviewMeshType::Sphere);
            const auto stride = def.Segments + 1;
            for (unsigned i = 0; i <= def.Stacks; ++i) {
                const auto& a = vertices[i * stride];
                const auto& b = vertices[i * stride + def.Segments];
                ok &= Check(a.Position == b.Position && b.TexCoord.x - a.TexCoord.x == 1.f,
                            "Sphere UV seam must duplicate position and span one period");
                if (i == 0 || i == def.Stacks) {
                    for (unsigned j = 0; j <= def.Segments; ++j) {
                        const auto& v = vertices[i * stride + j];
                        ok &= Check(v.Position == a.Position && std::isfinite(glm::length(v.TexCoord * repeats)),
                                    "Invalid pole");
                    }
                }
            }
            for (int angle = 0; angle < 360; angle += 15) {
                const auto rot = glm::mat3(glm::rotate(glm::mat4(1), glm::radians(float(angle)), glm::vec3(0,1,0)));
                float arc = 0;
                for (unsigned j = 0; j < def.Segments; ++j) {
                    const auto k = def.Stacks / 2 * stride + j;
                    arc += glm::distance(rot * vertices[k].Position, rot * vertices[k+1].Position);
                }
                ok &= Check(std::abs(arc / repeats.x / .85f - 1) < .02f, "Equatorial scale drift");
            }
            measured.Mapping.TileMeters.y = .425f;
            source.UseMaterialGraph = true;
            const auto graph = MaterialPreviewEnvironment::BuildEffectivePreviewMaterial(source, measured);
            const auto& uv = graph.GraphInstance.Overrides.at("UVTiling").Components;
            ok &= Check(source.GraphInstance.Overrides.empty() && uv[0] == repeats.x && uv[1] == repeats.x,
                        "Preview must isolate graph overrides and respect independent tile sizes");
            std::cout << "[scale] plane=" << plane.UVScale.x << " equator=" << repeats.x
                      << " meridian=" << repeats.y << " poses=24" << std::endl;
        }
        ok &= Check(cfg.Preset == MaterialPreviewPreset::DarkStudio, "Default preset must be DarkStudio");
        ok &= Check(std::abs(cfg.KeyAzimuthDeg - 38.0f) < 1e-4f && std::abs(cfg.KeyElevationDeg - 32.0f) < 1e-4f,
                    "Default studio key light must be 38/32 deg");
        ok &= Check(std::abs(cfg.KeyIntensity - 2.6f) < 1e-4f && std::abs(cfg.KeyAmbientIntensity - 0.08f) < 1e-4f,
                    "Default studio key intensity/ambient must be 2.6 / 0.08");
        ok &= Check(std::abs(cfg.RimAzimuthDeg + 140.0f) < 1e-4f && std::abs(cfg.RimIntensity - 0.35f) < 1e-4f,
                    "Default studio rim light must be -140 deg / 0.35");

        MaterialComponent mat{};
        mat.ReliefMode = MaterialReliefMode::None;
        ok &= Check(!MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat), "None relief must not auto-tessellate");

        mat.ReliefMode = MaterialReliefMode::Auto;
        mat.UseHeightMap = true;
        mat.HeightPath = "textures/test_h.png";
        mat.DisplacementMagnitude = 0.05f;
        ok &= Check(MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat),
                    "Auto relief with height+displacement must auto-tessellate");

        mat.SurfaceType = SurfaceType::Transparent;
        ok &= Check(!MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat),
                    "Transparent surface must not auto-tessellate");
        ok &= Check(MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(mat),
                    "Transparent surface must trigger refractive/checkerboard check");

        Scene scene;
        Entity key, rim, sky;
        MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(scene, cfg, false, key, rim, sky);
        ok &= Check(key && key.HasComponent<DirectionalLightComponent>() &&
                    key.GetComponent<DirectionalLightComponent>().CastShadows,
                    "Studio Key light must cast shadows");
        ok &= Check(sky && sky.HasComponent<SkyboxComponent>() &&
                    sky.GetComponent<SkyboxComponent>().HDRPath == "builtin://studio_softbox" &&
                    sky.GetComponent<SkyboxComponent>().EnvironmentLighting,
                    "Studio skybox must bind builtin://studio_softbox HDRI IBL");

        const SceneRenderSettings tessSettings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            cfg, true, true, false, false, false, false, &scene, nullptr);
        ok &= Check(tessSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed &&
                    tessSettings.EnableNaniteTessellation &&
                    tessSettings.MSAASamples == 1u &&
                    tessSettings.EnableFXAA &&
                    tessSettings.EnableShadows &&
                    tessSettings.EnableGTAO &&
                    tessSettings.EnableContactShadows,
                    "Tess preview settings must route through VisibilityBuffer + single-sample + FXAA + GTAO + ContactShadows");
        ok &= Check(tessSettings.ClearColor.a >= 0.99f && tessSettings.ClearColor.r < 0.02f,
                    "DarkStudio ClearColor must be opaque dark charcoal");

        auto measuredPOM = cfg;
        measuredPOM.Mapping.Physical = true;
        const auto measuredSettings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            measuredPOM, true, false, false, false, false, false, &scene, nullptr);
        ok &= Check(measuredSettings.EnableVirtualShadowMaps && !measuredSettings.EnableNaniteTessellation,
                    "Measured POM and tessellation need the same shadow policy without enabling displacement");

        cfg.Preset = MaterialPreviewPreset::Checkerboard;
        const SceneRenderSettings checkerSettings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            cfg, true, false, false, false, false, false, &scene, nullptr);
        ok &= Check(!checkerSettings.EnableNaniteTessellation, "Non-tess preview must override scene default");
        ok &= Check(checkerSettings.ClearColor.a < 0.1f, "Checkerboard preset must emit alpha=0 clear color");

        EffectiveRouteReport rep{};
        rep.EffectiveGeometryRoute = "VisibilityBuffer";
        const auto telem = MaterialPreviewEnvironment::BuildTelemetrySummary(
            MaterialPreviewLookDevConfig{}, true, nullptr, rep, false, 1234u);
        ok &= Check(telem.RouteLabel == "VisBuffer+Tess" &&
                    telem.IBLLabel == "IBL: Studio HDRI" &&
                    telem.ReliefLabel == "Relief: Tess" &&
                    telem.MicroTriangles == 1234u,
                    "Telemetry summary mismatch");

        // Batch J0 CPU checks: Solo node preview graph building, non-mutating Studio solo preview, and Shader Stats
        {
            const auto shaderDir = PathFromUtf8(std::string(KITE_SOURCE_DIR) + "/Engine/Resources/Shaders");
            RHIShaderLibrary::Get().SetShaderRootDirectory(shaderDir);
            struct CompilerGuard {
                bool Owns = false;
                ~CompilerGuard() {
                    if (Owns && RHIShaderCompiler::Get().IsInitialized()) {
                        RHIShaderCompiler::Get().Shutdown();
                    }
                }
            } compGuard;
            if (!RHIShaderCompiler::Get().IsInitialized()) {
                compGuard.Owns = RHIShaderCompiler::Get().Init();
                ok &= Check(compGuard.Owns, "RHIShaderCompiler::Init failed in StudioPreview CPU test");
            }

            auto makePin = [](std::string name, MaterialValueType type, std::vector<float> comps = {}) {
                MaterialGraphPin p;
                p.Name = std::move(name);
                p.Type = type;
                if (!comps.empty()) p.Default = MaterialValue{type, std::move(comps)};
                return p;
            };

            MaterialGraphDocument doc = MaterialGraph::Create("StudioPowerToolsTest");
            doc.Nodes.clear();
            {
                MaterialGraphNode master;
                master.ID = 1;
                master.Type = "PBRMasterOutput";
                master.Inputs = {
                    makePin("BaseColor", MaterialValueType::Float3, {0.5f, 0.5f, 0.5f}),
                    makePin("Metallic", MaterialValueType::Float, {0.0f}),
                    makePin("Roughness", MaterialValueType::Float, {0.5f}),
                    makePin("Normal", MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}),
                    makePin("Emission", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
                    makePin("AO", MaterialValueType::Float, {1.0f})
                };
                doc.Nodes.push_back(master);
            }
            {
                MaterialGraphNode c1; c1.ID = 2; c1.Type = "Constant";
                c1.Properties = {{"value", MaterialValue{MaterialValueType::Float, {0.35f}}}};
                c1.Outputs = {makePin("value", MaterialValueType::Float)};
                doc.Nodes.push_back(c1);
            }
            {
                MaterialGraphNode uv; uv.ID = 3; uv.Type = "InputUV";
                uv.Outputs = {makePin("uv", MaterialValueType::Float2)};
                doc.Nodes.push_back(uv);
            }
            {
                MaterialGraphNode c3; c3.ID = 4; c3.Type = "Constant";
                c3.Properties = {{"value", MaterialValue{MaterialValueType::Float3, {0.2f, 0.7f, 0.4f}}}};
                c3.Outputs = {makePin("value", MaterialValueType::Float3)};
                doc.Nodes.push_back(c3);
            }
            {
                MaterialGraphNode c4; c4.ID = 5; c4.Type = "Constant";
                c4.Properties = {{"value", MaterialValue{MaterialValueType::Float4, {0.1f, 0.4f, 0.8f, 1.0f}}}};
                c4.Outputs = {makePin("value", MaterialValueType::Float4)};
                doc.Nodes.push_back(c4);
            }
            {
                MaterialGraphNode makeAttr; makeAttr.ID = 6; makeAttr.Type = "MakeMaterialAttributes";
                makeAttr.Inputs = {
                    makePin("BaseColor", MaterialValueType::Float3, {0.3f, 0.6f, 0.8f}),
                    makePin("Metallic", MaterialValueType::Float, {0.0f}),
                    makePin("Roughness", MaterialValueType::Float, {0.4f}),
                    makePin("Normal", MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}),
                    makePin("Emission", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
                    makePin("AO", MaterialValueType::Float, {1.0f}),
                    makePin("Opacity", MaterialValueType::Float, {1.0f}),
                    makePin("WorldPositionOffset", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
                    makePin("Displacement", MaterialValueType::Float, {0.0f}),
                    makePin("PixelDepthOffset", MaterialValueType::Float, {0.0f})
                };
                makeAttr.Outputs = {makePin("attributes", MaterialValueType::MaterialAttributes)};
                doc.Nodes.push_back(makeAttr);
            }
            {
                MaterialGraphNode sw; sw.ID = 7; sw.Type = "StaticSwitch";
                sw.Properties = {{"name", std::string("UseAttrColor")}, {"defaultValue", true}};
                sw.Inputs = {
                    makePin("true", MaterialValueType::Float3, {0.8f, 0.2f, 0.2f}),
                    makePin("false", MaterialValueType::Float3, {0.2f, 0.2f, 0.8f})
                };
                sw.Outputs = {makePin("result", MaterialValueType::Float3)};
                doc.Nodes.push_back(sw);
            }
            doc.Connections = {
                {{7, "result"}, {1, "BaseColor"}},
                {{2, "value"}, {1, "Roughness"}}
            };

            // Verify BuildNodePreviewDocument for Float(2), Float2(3), Float3(4), Float4(5), MaterialAttributes(6)
            for (uint64_t soloId : {2ull, 3ull, 4ull, 5ull, 6ull}) {
                const MaterialGraphDocument soloDoc = MaterialGraphStudioPanel::BuildNodePreviewDocument(doc, soloId);
                MaterialHLSLSource hlsl;
                MaterialGraphDiagnostic diag;
                const bool lowered = MaterialGraphHLSL::Lower(soloDoc, hlsl, &diag);
                ok &= Check(lowered, "BuildNodePreviewDocument solo node #" + std::to_string(soloId) + " lower failed: " + diag.Message);
            }

            MaterialGraphStudioPanel studioPanel;
            ok &= Check(studioPanel.OpenSeededDocument(doc), "OpenSeededDocument failed in StudioPreview CPU test");
            ok &= Check(!studioPanel.IsDirty(), "OpenSeededDocument should start clean");
            std::string origSer;
            ok &= Check(MaterialGraph::Serialize(studioPanel.Session().Document(), origSer),
                        "Serialize original studio document failed");

            ok &= Check(studioPanel.StartPreviewingNode(4ull), "StartPreviewingNode(Float3) failed");
            ok &= Check(studioPanel.PreviewingNodeID() == 4ull && studioPanel.PreviewingPinName() == "value",
                        "PreviewingNodeID/PinName mismatch");
            std::string afterSer;
            ok &= Check(MaterialGraph::Serialize(studioPanel.Session().Document(), afterSer),
                        "Serialize studio document during solo preview failed");
            ok &= Check(!studioPanel.IsDirty() && afterSer == origSer,
                        "StartPreviewingNode must not mutate session document or dirty state");
            studioPanel.StopPreviewingNode();
            ok &= Check(!studioPanel.PreviewingNodeID().has_value(), "StopPreviewingNode did not clear preview state");

            const bool applied = studioPanel.Apply(RHIShaderFormat::DXIL);
            ok &= Check(applied, "MaterialGraphStudioPanel::Apply(DXIL) failed");
            const MaterialGraphShaderStats stats = studioPanel.ComputeCurrentShaderStats();
            ok &= Check(stats.HasCompiledProgram &&
                        stats.EstimatedFragmentInstructions > 0u &&
                        stats.ActiveRootSignatureDwords <= 64u &&
                        stats.StaticSwitchCount >= 1u &&
                        stats.StaticSwitchPermutations >= 2u,
                        "ComputeCurrentShaderStats reported invalid metrics");
        }

        // R13: AssetPreviewPanel caches material classification without re-reading disk after SetAsset()
        {
            const auto tmpDir = std::filesystem::temp_directory_path() / "kite_m52_r13_preview_cache";
            std::filesystem::remove_all(tmpDir);
            std::filesystem::create_directories(tmpDir);
            const auto matPath = tmpDir / "TestCachedMat.kiteasset";
            Material mat("TestCachedMat");
            mat.SetAlbedoColor({0.3f, 0.5f, 0.2f, 1.0f});
            ok &= Check(mat.Save(matPath), "R13 CPU test failed to save temporary material asset");

            AssetPreviewPanel preview;
            preview.SetAsset(matPath);
            ok &= Check(preview.HasAsset() && preview.IsMaterialPreview() && preview.IsPreviewDirty(),
                        "AssetPreviewPanel::SetAsset must cache IsMaterialPreview=true and mark preview dirty");

            // Remove the source file; cached IsMaterialPreview() must remain true without disk I/O
            std::error_code ec;
            std::filesystem::remove(matPath, ec);
            ok &= Check(preview.IsMaterialPreview(),
                        "AssetPreviewPanel::IsMaterialPreview must use cached asset kind without re-reading disk");

            MaterialComponent edited{};
            edited.AlbedoColor = {0.8f, 0.2f, 0.1f, 1.0f};
            preview.UpdateMaterialPreview(edited);
            ok &= Check(preview.IsPreviewDirty(),
                        "UpdateMaterialPreview must re-dirty static preview");

            preview.SetAsset({});
            ok &= Check(!preview.HasAsset() && !preview.IsMaterialPreview(),
                        "Clearing asset must reset cached IsMaterialPreview flag");
            std::filesystem::remove_all(tmpDir, ec);
        }

        std::cout << "[PASS] KiteM51StudioPreviewTests CPU checks passed." << std::endl;
#else
        ok &= Check(false, "KiteM51StudioPreviewTests requires KITE_HAS_EDITOR_UI");
#endif
        return ok;
    }

    bool RunBackendGPU(RHIType backend, const char* tag) {
#ifdef KITE_HAS_EDITOR_UI
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return gallery.empty();
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        const uint64_t valStart = GetRHIValidationErrorCount();
        bool ok = true;

        {
            RHISceneRenderer renderer;
            if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
            struct RendererGuard {
                RHIDevice* D = nullptr; RHISceneRenderer* R = nullptr;
                ~RendererGuard() { if (D) D->WaitIdle(); if (R) R->Shutdown(); }
            } renGuard{ &device, &renderer };

            if (!Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init failed")) return false;
            auto sphereMesh = RHIMeshRegistry::Get().GetSphere();
            if (!Check(sphereMesh != nullptr, std::string(tag) + ": GetSphere failed")) return false;

            const uint32_t kW = gallery.empty() ? 192u : 1024u, kH = kW;
            RHITexture col, dep;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51StudioPreviewCol");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            if (!Check(col.Init(colDesc) &&
                       dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51StudioPreviewDep")),
                       std::string(tag) + ": RT creation failed")) {
                return false;
            }

        auto toByte = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l)); };
        std::vector<uint8_t> albedoBytes(64u * 64u * 4u, 255u);
        std::vector<uint8_t> heightBytes(64u * 64u * 4u, 255u);
        std::vector<uint8_t> normBytes(64u * 64u * 4u, 255u);
        for (uint32_t y = 0u; y < 64u; ++y) {
            for (uint32_t x = 0u; x < 64u; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / 64.0f;
                const float v = (static_cast<float>(y) + 0.5f) / 64.0f;
                const float ridge = 0.5f + 0.5f * std::cos(u * 6.28318530718f * 4.0f) * std::sin(v * 6.28318530718f * 4.0f);
                const float hVal = (ridge > 0.35f) ? 1.0f : 0.1f;
                const size_t i = (static_cast<size_t>(y) * 64u + x) * 4u;
                albedoBytes[i + 0u] = toByte(0.12f + 0.14f * ridge);
                albedoBytes[i + 1u] = toByte(0.20f + 0.18f * ridge);
                albedoBytes[i + 2u] = toByte(0.07f + 0.07f * ridge);
                heightBytes[i + 0u] = heightBytes[i + 1u] = heightBytes[i + 2u] = toByte(hVal);

                const glm::vec3 n = glm::normalize(glm::vec3(
                    std::cos(u * 6.28318530718f * 4.0f) * 0.6f,
                    std::sin(v * 6.28318530718f * 4.0f) * 0.6f,
                    0.75f));
                normBytes[i + 0u] = toByte(n.x * 0.5f + 0.5f);
                normBytes[i + 1u] = toByte(n.y * 0.5f + 0.5f);
                normBytes[i + 2u] = toByte(n.z * 0.5f + 0.5f);
            }
        }
        auto albedoTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassAlb", std::move(albedoBytes));
        auto heightTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassH", std::move(heightBytes));
        auto normTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassN", std::move(normBytes));
        auto whiteTex = UploadMipMappedRGBA8(device, 4u, 4u, "M51StudioWhite", std::vector<uint8_t>(64u, 255u));
        if (!Check(albedoTex && heightTex && normTex && whiteTex, std::string(tag) + ": texture upload failed")) {
            return false;
        }

        PerspectiveCamera cam(45.0f, 1.0f, 0.05f, 24.0f);
        const glm::vec3 camPos(0.0f, 0.0f, 3.0f);
        cam.SetViewMatrix(glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), camPos);

        std::string shot;
        bool card = false, directOnly = false, noVSM = false;
        auto renderSceneSphere = [&](const MaterialPreviewLookDevConfig& cfg,
                                     const std::shared_ptr<RHIMaterial>& rhiMat,
                                     bool wantsTess,
                                     std::vector<uint32_t>& outPx,
                                     RenderResult& outRes,
                                     bool& outTessActive,
                                     bool& outUsedIBL) {
            Scene scene;
            Entity key, rim, sky;
            MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(scene, cfg, false, key, rim, sky);

            if (directOnly || card) {
                auto& env = sky.GetComponent<SkyboxComponent>();
                env.EnvironmentLighting = false;
                env.Intensity = 0;
            }
            Entity sphereEnt = scene.CreateEntity("PreviewSphere");
            auto& mc = sphereEnt.AddComponent<MeshInstance3D>();
            mc.AssetPath = card ? "builtin://plane" : "builtin://sphere";
            mc.RHIMeshAsset = card ? RHIMeshRegistry::Get().GetPlane() : sphereMesh;
            if (shot == "vsm" || shot == "cascades") {
                auto ground = scene.CreateEntity("ShadowReceiver");
                auto& transform = ground.GetComponent<TransformComponent>();
                transform.Translation = {0,-1.08f,0};
                transform.Scale = glm::vec3(8);
                auto& receiver = ground.AddComponent<MeshInstance3D>();
                receiver.AssetPath = "builtin://plane";
                receiver.RHIMeshAsset = RHIMeshRegistry::Get().GetPlane();
                receiver.RHIMaterialAsset = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
            }
            if (card) {
                auto& transform = sphereEnt.GetComponent<TransformComponent>();
                transform.Rotation = glm::angleAxis(glm::radians(90.f), glm::vec3(1,0,0));
                transform.Scale = glm::vec3(2);
            }
            mc.RHIMaterialAsset = rhiMat;

            SceneRenderSettings settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
                cfg, true, wantsTess, false, false, false, false, &scene, nullptr);

            if (!shot.empty()) settings.MSAASamples = 1;
            if (card) {
                settings.ToneMappingMode = 3;
                settings.EnableFXAA = settings.EnableGTAO = settings.EnableContactShadows = settings.EnableShadows = false;
            }
            if (shot.starts_with("ao")) {
                settings.GTAOMultiBounce = 0.f;
                settings.EnableGTAO = settings.EnableContactShadows = false;
                settings.ToneMappingMode = 3;
            }
            if (noVSM) settings.EnableVirtualShadowMaps = false;
            SceneExtractionOptions exOpts{};
            exOpts.CameraOverride = &cam;
            exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
            exOpts.ResolveResources = true;

            for (int f = 0; f < 3; ++f) {
                RenderWorld w{};
                ExtractRenderWorldInto(scene, w, exOpts);
                if (!w.DirectionalLight || !w.DirectionalLight->CastsShadows ||
                    std::abs(w.DirectionalLight->Intensity - (cfg.EnableKeyLight ? cfg.KeyIntensity : 0.f)) > .001f)
                    return Check(false, "Studio key light lost primary shadow ownership");
                if (!ResolveRenderWorldResources(w)) return false;
                const bool moving = shot.starts_with("orbit") || shot.starts_with("travel");
                renderer.RenderWorldView(w, cam, &col, &dep, settings, nullptr, {},
                                         f == 0 && (!moving || shot == "orbit0" || shot == "travel10"));
                if (!renderer.WasLastRenderSuccessful()) return Check(false, "Preview warmup failed " + shot);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            outRes.Success = true;
            outRes.EffectiveRoute = diag.EffectiveRoute;
            outTessActive = diag.NaniteTelemetry.TessellationActive && (diag.NaniteTelemetry.TessellatedInstanceCount >= 1u);
            outUsedIBL = (diag.EffectiveRoute.EffectiveLightingRoute.find("IBL") != std::string::npos) ||
                         (!diag.EffectiveRoute.EffectiveProbeStorageMode.empty() && diag.EffectiveRoute.EffectiveProbeStorageMode != "None");
            if (!ReadbackColor(device, col, outPx)) return false;
            if (shot.empty()) return true;
            const auto dir = gallery / tag / shot;
            MaterialGeometryCapture geometry;
            const auto& route = diag.EffectiveRoute.EffectiveGeometryRoute;
            if (route.empty() || (wantsTess && route != "VisibilityIndexedIndirect")) return false;
            std::cout << "[probe] " << shot << " center=" << (outPx[kH/2*kW+kW/2]&255) << " route=" << route
                      << " shadows=" << diag.EffectiveRoute.EffectiveShadowRoute << std::endl;
            if (!geometry.Read(renderer, dep, wantsTess) ||
                !geometry.Write(dir, cam.GetProjectionMatrixZO(), route, 0, true)) return false;
            std::ofstream color(dir/"color.rgba", std::ios::binary);
            color.write(reinterpret_cast<const char*>(outPx.data()), outPx.size()*4);
            color.close();
            std::ofstream meta(dir/"camera.json");
            meta << std::setprecision(9) << "{\"view_column_major\":[";
            for (int i=0; i<16; ++i) meta << (i ? "," : "") << cam.GetViewMatrix()[i/4][i%4];
            meta << "],\"fov\":45,\"near\":0.05,\"far\":24,\"exposure\":" << settings.Exposure
                 << ",\"vsm_active\":" << std::boolalpha << diag.VSMTelemetry.Active
                 << ",\"key_azimuth\":" << cfg.KeyAzimuthDeg << ",\"key_elevation\":" << cfg.KeyElevationDeg
                 << ",\"key_intensity\":" << cfg.KeyIntensity << ",\"ambient\":" << cfg.KeyAmbientIntensity
                 << ",\"environment\":\"" << (directOnly || card ? "disabled" : "builtin://studio_softbox") << "\""
                 << ",\"shadow_route\":\"" << diag.EffectiveRoute.EffectiveShadowRoute << "\""
                 << ",\"tonemap\":" << settings.ToneMappingMode << ",\"vsm_requested\":" << std::boolalpha
                 << settings.EnableVirtualShadowMaps << ",\"tess\":" << wantsTess
                 << ",\"ibl\":" << outUsedIBL << ",\"key\":" << cfg.EnableKeyLight
                 << ",\"rim\":" << cfg.EnableRimLight << "}\n";
            meta.close();
            if (card) {
                auto* hdr = renderer.GetIntermediateHDRTarget();
                std::vector<uint64_t> pixels;
                if (!hdr || hdr->GetFormat() != RHITextureFormat::RGBA16_FLOAT ||
                    !ReadbackColor(device, *hdr, pixels, RHIResourceLayout::ShaderResource)) return false;
                std::ofstream linear(dir/"linear.rgba16f", std::ios::binary);
                linear.write(reinterpret_cast<const char*>(pixels.data()), pixels.size()*sizeof(uint64_t));
                linear.close();
                if (!linear) return false;
            }
            const auto center = outPx[kH/2*kW+kW/2];
            std::cout << "[capture] " << tag << "/" << shot << " route=" << route
                      << " center=" << (center & 255) << " tess=" << outTessActive << std::endl;
            return color && meta && (!wantsTess || outTessActive);
        };

        // 1. Procedural Studio Softbox IBL-only verification on chrome sphere (Key=0, Rim=0)
        if (gallery.empty()) {
            RHIMaterialDesc chromeMd{};
            chromeMd.Name = "M51StudioChrome";
            chromeMd.ShadingModel = RHIShadingModel::SolidColor;
            chromeMd.BaseColor = { 0.92f, 0.92f, 0.94f, 1.0f };
            chromeMd.Metallic = 1.0f;
            chromeMd.Roughness = 0.14f;
            auto chromeRhi = std::make_shared<RHIMaterial>(chromeMd);
            MaterialComponent chromeComp{};
            chromeComp.AlbedoColor = chromeMd.BaseColor;
            chromeComp.Metallic = chromeMd.Metallic;
            chromeComp.Roughness = chromeMd.Roughness;

            MaterialPreviewLookDevConfig iblOnlyCfg{};
            iblOnlyCfg.EnableKeyLight = false;
            iblOnlyCfg.EnableRimLight = false;
            std::vector<uint32_t> pxChrome;
            RenderResult resChrome{};
            bool tessA = false, usedIBL = false;
            ok &= Check(renderSceneSphere(iblOnlyCfg, chromeRhi, false, pxChrome, resChrome, tessA, usedIBL),
                        std::string(tag) + ": Studio Softbox IBL chrome render failed");
            double centerLuma = 0.0;
            uint32_t centerCount = 0u;
            for (uint32_t y = kH / 2u - 28u; y < kH / 2u + 28u; ++y) {
                for (uint32_t x = kW / 2u - 28u; x < kW / 2u + 28u; ++x) {
                    centerLuma += SRGBPixelLuma(pxChrome[size_t(y) * kW + x]);
                    ++centerCount;
                }
            }
            const double meanChrome = centerLuma / std::max(1u, centerCount);
            std::cout << "[INFO] " << tag << " StudioSoftboxIBL: chromeCenterLuma=" << meanChrome
                      << " useIBL=" << (usedIBL ? 1 : 0) << "\n";
            ok &= Check(meanChrome > 0.04, std::string(tag) + ": Studio Softbox HDRI IBL must illuminate chrome sphere without key/rim lights");
        }

        // 2. Grass PBR Sphere under Dark Studio Rig: POM vs NaniteTessellation
        auto makeGrassMat = [&](bool useTess, float dispMag) {
            RHIMaterialDesc md{};
            md.Name = useTess ? "M51StudioGrassTess" : "M51StudioGrassPOM";
            md.TextureMode = TextureMode::SeparateMaps;
            md.ShadingModel = RHIShadingModel::TexturedPBR;
            md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            md.Roughness = 0.72f;
            md.Metallic = 0.0f;
            md.Specular = 0.35f;
            md.MicroShadowStrength = 0.8f;
            md.SpecularAAStrength = 0.5f;
            md.ReliefMode = useTess ? MaterialReliefMode::NaniteTessellation : MaterialReliefMode::ParallaxOcclusion;
            md.UseHeightMap = true;
            md.HeightScale = 0.036f;
            md.DisplacementMagnitude = useTess ? dispMag : 0.0f;
            md.DisplacementCenter = 0.5f;
            auto mat = std::make_shared<RHIMaterial>(md);
            mat->SetAlbedoTexture(albedoTex);
            mat->SetNormalTexture(normTex);
            mat->SetHeightTexture(heightTex);

            MaterialComponent mc{};
            mc.AlbedoColor = md.BaseColor;
            mc.Roughness = md.Roughness;
            mc.Metallic = md.Metallic;
            mc.Specular = md.Specular;
            mc.MicroShadowStrength = md.MicroShadowStrength;
            mc.SpecularAAStrength = md.SpecularAAStrength;
            mc.ReliefMode = md.ReliefMode;
            mc.UseHeightMap = true;
            mc.HeightScale = md.HeightScale;
            mc.DisplacementMagnitude = md.DisplacementMagnitude;
            mc.DisplacementCenter = md.DisplacementCenter;
            return std::pair{ mat, mc };
        };

        auto [pomMat, pomComp] = makeGrassMat(false, 0.0f);
        auto [tessMat, tessComp] = makeGrassMat(true, 0.14f);

        MaterialPreviewLookDevConfig studioCfg{};
        if (!gallery.empty()) {
            std::vector<uint32_t> px;
            RenderResult result{};
            bool active = false, ibl = false;
            auto capture = [&](std::string name, const std::shared_ptr<RHIMaterial>& mat,
                               bool tess, const MaterialPreviewLookDevConfig& rig) {
                shot = name;
                return Check(renderSceneSphere(rig, mat, tess, px, result, active, ibl),
                             std::string(tag) + ": capture failed " + name);
            };
            auto dark = studioCfg;
            dark.EnableKeyLight = dark.EnableRimLight = false;
            dark.KeyAmbientIntensity = 0;
            card = true;
            for (float linear : {.18f, 1.f}) {
                RHIMaterialDesc d{};
                d.BaseColor = {0,0,0,1};
                d.CullMode = CullMode::None;
                d.Specular = 0;
                d.EmissiveIntensity = 1;
                d.EmissiveColor = glm::vec3(linear);
                if (!capture(linear == 1 ? "white" : "gray18", std::make_shared<RHIMaterial>(d), false, dark)) return false;
                for (unsigned y=400; y<624; ++y) for (unsigned x=400; x<624; ++x) {
                    for (int shift : {0,8,16}) {
                        const double code = ((px[y*kW+x] >> shift) & 255) / 255.;
                        const double decoded = std::pow((code + .055)/1.055, 2.4);
                        if (std::abs(decoded-linear) > .005) {
                            ok &= Check(false, "Card display transfer differs from reference");
                            y=624; x=624; break;
                        }
                    }
                }
            }
            RHIMaterialDesc swatch{};
            swatch.CullMode = CullMode::None;
            swatch.BaseColor = {0,0,0,1};
            swatch.Specular = 0;
            swatch.EmissiveIntensity = 1;
            swatch.EmissiveColor = {32.f/255, 128.f/255, 224.f/255};
            if (!capture("baseColor", std::make_shared<RHIMaterial>(swatch), false, dark)) return false;
            card = false;
            RHIMaterialDesc gray{};
            gray.BaseColor = {.18f,.18f,.18f,1};
            gray.Roughness = .6f;
            auto ball = std::make_shared<RHIMaterial>(gray);
            auto direct = studioCfg;
            direct.KeyAmbientIntensity = 0;
            directOnly = true;
            ok &= capture("direct", ball, false, direct);
            directOnly = false;
            ok &= capture("indirect", ball, false, dark);
            ok &= capture("final", ball, false, studioCfg);
            gray.Metallic = 1;
            gray.BaseColor = {.92f,.92f,.92f,1};
            gray.Roughness = .14f;
            auto metal = std::make_shared<RHIMaterial>(gray);
            ok &= capture("specular", metal, false, dark);
            ok &= capture("metal", metal, false, studioCfg);
            RHIMaterialDesc soil{};
            soil.BaseColor = {.047f,.027f,.015f,1};
            soil.Roughness = .34f;
            auto wet = std::make_shared<RHIMaterial>(soil);
            wet->SetNormalTexture(normTex);
            ok &= capture("soil", wet, false, studioCfg);
            // Linear indirect diffuse control. Disable screen AO, multi-bounce and specular.
            RHIMaterialDesc cavity{};
            cavity.BaseColor = {.4f,.4f,.4f,1};
            cavity.Specular = 0;
            cavity.EnableEnvironmentReflections = false;
            cavity.ShadingModel = RHIShadingModel::TexturedPBR;
            auto halfAO = UploadMipMappedRGBA8(device, 4, 4, "Cavity", std::vector<uint8_t>(64, 128));
            if (!halfAO) return false;
            for (const int ao : {0, 50, 100}) {
                cavity.AO = ao / 100.f;
                auto material = std::make_shared<RHIMaterial>(cavity);
                material->SetAOTexture(halfAO);
                ok &= capture("ao" + std::to_string(ao), material, false, dark);
            }
            for (int strength : {0, 1}) {
                pomMat->SetPOMSelfShadowStrength(float(strength));
                ok &= capture("pom" + std::to_string(strength), pomMat, false, studioCfg);
            }
            tessMat->SetNormalStrength(0);
            ok &= capture("geometry", tessMat, true, studioCfg);
            tessMat->SetNormalStrength(1);
            ok &= capture("macro", tessMat, true, studioCfg);
            tessMat->SetTexture(RHITextureSlot::DetailNormal, normTex);
            tessMat->SetTexture(RHITextureSlot::DetailMask, whiteTex);
            tessMat->GetDesc().DetailUVScale = glm::vec2(3);
            ok &= capture("detail", tessMat, true, studioCfg);
            const glm::vec3 shadowEye(0,1.6f,4.2f);
            cam.SetViewMatrix(glm::lookAt(shadowEye, glm::vec3(0,-.35f,0), glm::vec3(0,1,0)), shadowEye);
            auto shadowRig = studioCfg;
            shadowRig.KeyAzimuthDeg = 92.f;
            shadowRig.KeyElevationDeg = 54.f;
            ok &= capture("vsm", tessMat, true, shadowRig);
            noVSM = true;
            ok &= capture("cascades", tessMat, true, shadowRig);
            noVSM = false;
            // Track the original +Z surface point as the camera moves around the sphere.
            int frame = 0;
            for (int degrees : {0, 15, 30, 45, 60, 60, 45, 30, 15, 0}) {
                const float a = glm::radians(float(degrees));
                const glm::vec3 eye = 3.f * glm::vec3(std::sin(a), 0, std::cos(a));
                cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0), glm::vec3(0,1,0)), eye);
                ok &= capture("orbit" + std::to_string(frame++), tessMat, true, studioCfg);
            }
            for (int distance : {3,4,5,6,5,4,3}) {
                const glm::vec3 eye(0,0,float(distance));
                cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0), glm::vec3(0,1,0)), eye);
                ok &= capture("travel" + std::to_string(frame++), tessMat, true, studioCfg);
            }
            ok &= GetRHIValidationErrorCount() == valStart;
        } else {
        std::vector<uint32_t> pxPOM, pxTess;
        RenderResult resPOM{}, resTess{};
        bool pomTessActive = false, tessActive = false, iblPOM = false, iblTess = false;
        ok &= Check(renderSceneSphere(studioCfg, pomMat, false, pxPOM, resPOM, pomTessActive, iblPOM) &&
                    renderSceneSphere(studioCfg, tessMat, true, pxTess, resTess, tessActive, iblTess),
                    std::string(tag) + ": Grass Studio Look-Dev renders failed");

        const float bgLumaPOM = SRGBPixelLuma(pxPOM[8u * kW + 8u]);
        const float bgLumaTess = SRGBPixelLuma(pxTess[8u * kW + 8u]);

        // Sphere projected radius is ~78px (Fg~19491); sample interior body r in [22, 60] away from outer Fresnel rim
        double litSum = 0.0, shadowSum = 0.0;
        uint32_t litCnt = 0u, shadowCnt = 0u;
        const float cx = kW * 0.5f, cy = kH * 0.5f;
        for (uint32_t y = 0u; y < kH; ++y) {
            for (uint32_t x = 0u; x < kW; ++x) {
                const float dx = static_cast<float>(x) - cx;
                const float dy = static_cast<float>(y) - cy;
                const float r2 = dx * dx + dy * dy;
                if (r2 < 22.0f * 22.0f || r2 > 60.0f * 60.0f) continue;
                const float l = SRGBPixelLuma(pxPOM[size_t(y) * kW + x]);
                if (dx > 18.0f && dy < -18.0f) {
                    litSum += l;
                    ++litCnt;
                } else if (dx < -18.0f && dy > 18.0f) {
                    shadowSum += l;
                    ++shadowCnt;
                }
            }
        }
        const double litLuma = litSum / std::max(1u, litCnt);
        const double shadowLuma = shadowSum / std::max(1u, shadowCnt);
        const double contrast = litLuma / std::max(shadowLuma, 1e-4);

        const uint32_t fgPOM = CountSphereForeground(pxPOM, pxPOM[8u * kW + 8u]);
        const uint32_t fgTess = CountSphereForeground(pxTess, pxTess[8u * kW + 8u]);

        std::cout << "[INFO] " << tag << " StudioPreview: BgLuma=(" << bgLumaPOM << "," << bgLumaTess
                  << "), LitVsShadow=(" << litLuma << "/" << shadowLuma << ", ratio=" << contrast
                  << "), Fg(" << fgPOM << " -> " << fgTess << "), RouteTess=" << resTess.EffectiveRoute.EffectiveGeometryRoute
                  << ", TessActive=" << (tessActive ? 1 : 0) << "\n";

        ok &= Check(bgLumaPOM < 0.12f && bgLumaTess < 0.12f,
                    std::string(tag) + ": Dark Studio background luminance must be < 0.12");
        ok &= Check(contrast >= 2.5,
                    std::string(tag) + ": Studio key-vs-shadow hemisphere contrast must be >= 2.5x");
        ok &= Check(tessActive && resTess.EffectiveRoute.EffectiveGeometryRoute.find("Visibility") != std::string::npos,
                    std::string(tag) + ": Tess preview must execute through VisibilityBuffer");
        ok &= Check(fgTess > fgPOM + 20u,
                    std::string(tag) + ": Displaced tess preview silhouette must expand");
        }

        }

        // 3. Batch J0: MaterialInstanceEditorPanel Embedded 3D Look-Dev Preview + live scalar override delta
        if (gallery.empty()) {
            if (!Check(RenderService::Get().Init(), std::string(tag) + ": RenderService::Init failed")) return false;
            struct ServiceGuard {
                RHIDevice* D = nullptr;
                ~ServiceGuard() {
                    if (D) D->WaitIdle();
                    RenderService::Get().Shutdown();
                }
            } svcGuard{ &device };

            MaterialGraphDocument masterDoc = MaterialGraph::Create("M_InstancePreviewMaster");
            masterDoc.Identity = 519901ull;
            masterDoc.Parameters = {
                {"AlbedoTint", MaterialValue{MaterialValueType::Float3, {0.9f, 0.1f, 0.1f}}}
            };
            MaterialGraphNode paramNode;
            paramNode.ID = 2ull;
            paramNode.Type = "ParameterRef";
            paramNode.Attributes = {{"parameter", std::string("AlbedoTint"), {}}};
            paramNode.Outputs = {{"value", MaterialValueType::Float3, {}}};
            masterDoc.Nodes.push_back(std::move(paramNode));
            masterDoc.Connections = {
                {{2ull, "value"}, {1ull, "BaseColor"}, {}}
            };

            MaterialInstanceLookupFn lookupFn = [&](std::string_view assetPath, UUID) -> MaterialInstanceLoadedAsset {
                MaterialInstanceLoadedAsset loaded;
                if (assetPath == "virtual://M_InstancePreviewMaster") {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                    loaded.CanonicalPath = "virtual://M_InstancePreviewMaster";
                    loaded.IdentityUUID = masterDoc.Identity;
                    loaded.Graph = masterDoc;
                }
                return loaded;
            };

            MaterialInstanceDocument instDoc = MaterialInstanceCodec::Create(
                "MI_PreviewTest", "virtual://M_InstancePreviewMaster", masterDoc.Identity);

            MaterialInstanceEditorPanel instPanel;
            struct PanelGuard {
                RHIDevice* D = nullptr;
                MaterialInstanceEditorPanel* P = nullptr;
                ~PanelGuard() {
                    if (D) D->WaitIdle();
                    if (P) P->Shutdown();
                }
            } panelGuard{ &device, &instPanel };

            instPanel.SetDocument(instDoc, std::nullopt, lookupFn);
            ok &= Check(instPanel.IsResolvedValid(), std::string(tag) + ": Instance preview resolve failed: " + instPanel.Diagnostic());

            bool renderedRed = false;
            for (int f = 0; f < 2; ++f) {
                renderedRed = instPanel.RenderPreviewToTarget();
            }
            auto* texRed = instPanel.GetPreviewColorTexture();
            ok &= Check(renderedRed && texRed != nullptr && instPanel.GetLastPreviewRenderResult().Success,
                        std::string(tag) + ": MaterialInstanceEditorPanel initial render failed: " + instPanel.GetPreviewDiagnostic());

            std::vector<uint32_t> pxRed, pxBlue;
            ok &= Check(texRed && device.WaitIdle() && ReadbackColor(device, *texRed, pxRed),
                        std::string(tag) + ": Instance red readback failed");

            ok &= Check(instPanel.SetScalarOverride("AlbedoTint", MaterialValue{MaterialValueType::Float3, {0.1f, 0.2f, 0.95f}}),
                        std::string(tag) + ": SetScalarOverride failed");
            bool renderedBlue = false;
            for (int f = 0; f < 2; ++f) {
                renderedBlue = instPanel.RenderPreviewToTarget();
            }
            auto* texBlue = instPanel.GetPreviewColorTexture();
            ok &= Check(renderedBlue && texBlue != nullptr && instPanel.GetLastPreviewRenderResult().Success,
                        std::string(tag) + ": MaterialInstanceEditorPanel mutated render failed: " + instPanel.GetPreviewDiagnostic());
            ok &= Check(texBlue && device.WaitIdle() && ReadbackColor(device, *texBlue, pxBlue),
                        std::string(tag) + ": Instance blue readback failed");

            if (!pxRed.empty() && pxRed.size() == pxBlue.size()) {
                const uint32_t pw = texBlue->GetWidth();
                const uint32_t ph = texBlue->GetHeight();
                double sumRedR = 0.0, sumRedB = 0.0, sumBlueR = 0.0, sumBlueB = 0.0;
                uint32_t cnt = 0u;
                for (uint32_t y = ph / 2u - 28u; y < ph / 2u + 28u; ++y) {
                    for (uint32_t x = pw / 2u - 28u; x < pw / 2u + 28u; ++x) {
                        const uint32_t pr = pxRed[size_t(y) * pw + x];
                        const uint32_t pb = pxBlue[size_t(y) * pw + x];
                        sumRedR += double(pr & 255u) / 255.0;
                        sumRedB += double((pr >> 16u) & 255u) / 255.0;
                        sumBlueR += double(pb & 255u) / 255.0;
                        sumBlueB += double((pb >> 16u) & 255u) / 255.0;
                        ++cnt;
                    }
                }
                const double avgRedR = sumRedR / std::max(1u, cnt);
                const double avgRedB = sumRedB / std::max(1u, cnt);
                const double avgBlueR = sumBlueR / std::max(1u, cnt);
                const double avgBlueB = sumBlueB / std::max(1u, cnt);
                std::cout << "[INFO] " << tag << " InstancePreview Delta: RedAvg=(" << avgRedR << "," << avgRedB
                          << ") -> BlueAvg=(" << avgBlueR << "," << avgBlueB << ")\n";
                ok &= Check((avgRedR - avgBlueR) > 0.12 && (avgBlueB - avgRedB) > 0.12,
                            std::string(tag) + ": Instance preview live AlbedoTint override did not produce expected color shift");
            }
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 RHI/NRI validation errors");
        return ok;
#else
        (void)backend; (void)tag;
        return false;
#endif
    }

    bool RunGPUTests() {
        Log::Init();
        bool ok = RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
        ok &= RunBackendGPU(RHIType::Vulkan, "Vulkan");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    bool cpuOnly = false;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") cpuOnly = true;
        if (std::string_view(argv[i]) == "--gpu") gpuOnly = true;
        if (std::string_view(argv[i]) == "--gallery") {
            if (++i >= argc) return 2;
            gallery = std::filesystem::absolute(argv[i]);
            if (std::filesystem::exists(gallery)) return 2;
            gpuOnly = true;
        }
    }

    bool ok = true;
    if (!gpuOnly) ok &= RunCPUTests();
    if (!cpuOnly) ok &= RunGPUTests();

    if (ok) {
        std::cout << "[PASS] KiteM51StudioPreviewTests passed." << std::endl;
        return 0;
    }
    return 1;
}
