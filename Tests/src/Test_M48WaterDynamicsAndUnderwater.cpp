#include "Test_MinimalRenderSettings.hpp"
#include <Kite/AudioComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/WorldQueryRegistry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {
    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool ContainsPass(const RenderFrameDiagnostics& diag, std::string_view name) {
        for (const auto& p : diag.Passes) {
            if (p.Name == name) return true;
        }
        return false;
    }

    bool LoadShaderText(const std::filesystem::path& path, std::string& outSource) {
        std::ifstream file(path, std::ios::in | std::ios::binary);
        if (!file.is_open()) return false;
        std::ostringstream ss;
        ss << file.rdbuf();
        outSource = ss.str();
        return !outSource.empty();
    }

    bool CompileDualFormatShader(const std::filesystem::path& shaderDir,
                                 const char* filename,
                                 const char* entryPoint,
                                 RHI::RHIShaderStage stage,
                                 const char* shaderModel) {
        const std::filesystem::path fullPath = shaderDir / filename;
        std::string source;
        if (!Check(LoadShaderText(fullPath, source), std::string("Failed to read shader ") + fullPath.string())) {
            return false;
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        for (const auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
            RHI::RHIShaderCompileDesc desc{};
            desc.Source = source;
            desc.SourcePath = fullPath.string();
            desc.IncludeDirs = { shaderDir.string() };
            desc.EntryPoint = entryPoint;
            desc.Stage = stage;
            desc.HLSLVersion = "2021";
            desc.ShaderModel = shaderModel;
            desc.Format = fmt;
            desc.EnableVulkanDXLayout = true;
            desc.VulkanTargetEnv = "vulkan1.3";
            desc.Optimization = true;
            const auto res = compiler.Compile(desc);
            if (!Check(res.Success && res.Bytecode.IsValid(),
                       std::string(filename) + ":" + entryPoint + " (" +
                           (fmt == RHI::RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage)) {
                return false;
            }
        }
        return true;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M48Wave2Readback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
                const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                const double d = va - vb;
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    glm::vec3 MeanRectRGB(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        if (px.size() < static_cast<size_t>(w) * h) return glm::vec3(0.0f);
        glm::vec3 sum(0.0f);
        uint32_t cnt = 0u;
        x1 = (std::min)(x1, w);
        y1 = (std::min)(y1, h);
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * w + x];
                sum.r += static_cast<float>((c >> 0u) & 0xFFu) / 255.0f;
                sum.g += static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
                sum.b += static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
                ++cnt;
            }
        }
        return (cnt > 0u) ? (sum / static_cast<float>(cnt)) : glm::vec3(0.0f);
    }

    struct TestMaterialPair {
        std::shared_ptr<RHI::RHIMaterial> NativeMat;
        RenderMaterialRecord WorldRec{};
    };

    TestMaterialPair MakeSolidPBRMaterial(const char* name,
                                          const glm::vec4& baseColor,
                                          float roughness,
                                          float metallic) {
        RHI::RHIMaterialDesc desc{};
        desc.Name = name;
        desc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        desc.BaseColor = baseColor;
        desc.Roughness = roughness;
        desc.Metallic = metallic;

        TestMaterialPair out{};
        out.NativeMat = std::make_shared<RHI::RHIMaterial>(desc);
        out.WorldRec.RHIMaterialAsset = out.NativeMat;
        out.WorldRec.AlbedoColor = baseColor;
        out.WorldRec.Roughness = roughness;
        out.WorldRec.Metallic = metallic;
        return out;
    }

    MaterialGraphPin MakePin(std::string name, MaterialValueType type, std::vector<float> def = {}) {
        MaterialGraphPin pin;
        pin.Name = std::move(name);
        pin.Type = type;
        if (!def.empty()) pin.Default = MaterialValue{ type, std::move(def) };
        return pin;
    }

    MaterialGraphDocument MakeShorelineWetnessGraph() {
        MaterialGraphDocument doc = MaterialGraph::Create("ShorelineWetRock");
        MaterialGraphNode wet{};
        wet.ID = 10u;
        wet.Type = "ShorelineWetness";
        wet.Outputs = {
            MakePin("wetness", MaterialValueType::Float),
            MakePin("waterHeight", MaterialValueType::Float),
            MakePin("depthBelowWater", MaterialValueType::Float)
        };
        MaterialGraphNode roughLerp{};
        roughLerp.ID = 11u;
        roughLerp.Type = "Lerp";
        roughLerp.Inputs = {
            MakePin("a", MaterialValueType::Float, { 0.85f }),
            MakePin("b", MaterialValueType::Float, { 0.08f }),
            MakePin("alpha", MaterialValueType::Float, { 0.0f })
        };
        roughLerp.Outputs = { MakePin("result", MaterialValueType::Float) };
        doc.Nodes.push_back(wet);
        doc.Nodes.push_back(roughLerp);
        doc.Connections.push_back({ { 10u, "wetness" }, { 11u, "alpha" } });
        doc.Connections.push_back({ { 11u, "result" }, { 1u, "Roughness" } });
        return doc;
    }

    void SetCameraLookAt(PerspectiveCamera& cam, const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up) {
        cam.SetViewMatrix(glm::lookAt(eye, target, up), eye);
    }

    bool RunCPUChecks() {
        bool ok = true;
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        RHI::RHIShaderCompiler::Get().Init();
        ok &= CompileDualFormatShader(shaderDir, "WaterFFTSpectrumCS.hlsl", "CSWaterFFT", RHI::RHIShaderStage::Compute, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "WaterShallowWaveCS.hlsl", "CSShallowWaveStep", RHI::RHIShaderStage::Compute, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "WaterCaustics.hlsl", "VSCausticsMain", RHI::RHIShaderStage::Vertex, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "WaterCaustics.hlsl", "PSCausticsMain", RHI::RHIShaderStage::Fragment, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "UnderwaterPost.hlsl", "VSUnderwaterMain", RHI::RHIShaderStage::Vertex, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "UnderwaterPost.hlsl", "PSUnderwaterMain", RHI::RHIShaderStage::Fragment, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "WaterSurface.hlsl", "VSWaterMain", RHI::RHIShaderStage::Vertex, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "WaterSurface.hlsl", "PSWaterMain", RHI::RHIShaderStage::Fragment, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "ForwardPBR.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, "6_0");
        ok &= CompileDualFormatShader(shaderDir, "ForwardPBR.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, "6_0");

        // ShorelineWetness MaterialGraph lowering + DXIL/SPIR-V root sig check
        {
            const MaterialGraphDocument doc = MakeShorelineWetnessGraph();
            MaterialHLSLSource hlsl{};
            MaterialGraphDiagnostic diag{};
            const bool lowered = MaterialGraphHLSL::Lower(doc, hlsl, &diag);
            ok &= Check(lowered && hlsl.SurfaceFunction.find("KiteEvaluateShorelineWetness(") != std::string::npos,
                        "ShorelineWetness MaterialGraph lowering failed: " + diag.Message);
            CompiledMaterialGraphProgram dxilProg{}, spirvProg{};
            ok &= Check(MaterialGraphProgram::Compile(doc, RHI::RHIShaderFormat::DXIL, dxilProg, &diag),
                        "ShorelineWetness DXIL compile failed: " + diag.Message);
            ok &= Check(MaterialGraphProgram::Compile(doc, RHI::RHIShaderFormat::SPIRV, spirvProg, &diag),
                        "ShorelineWetness SPIRV compile failed: " + diag.Message);
            const uint32_t dwords = ComputeAutoPipelineLayoutRootDwords(dxilProg.Reflection.BuildPipelineLayoutDesc(10u));
            ok &= Check(dwords <= 64u, "ShorelineWetness MaterialGraph exceeded 64 DWORD root budget");
        }

        // SceneAudioBridge underwater depth & flow speed query verification
        {
            SceneData scene;
            const uint64_t sceneId = scene.GetInstanceId();
            const uint64_t ownerId = 4802ull;
            WorldQueryRegistry::RegisterWaterSurfaceProviderD(
                ownerId, 1ull,
                [sceneId](uint64_t sid, double, double, WaterSurfaceSample& out) {
                    if (sid != sceneId) return false;
                    out.Valid = true;
                    out.BodyKind = 2u; // River
                    out.SurfaceHeightD = 2.0;
                    out.FlowVelocity = { 3.0f, 0.0f, 4.0f };
                    out.WaterDepth = 5.0f;
                    return true;
                });

            auto listener = scene.CreateEntity("WaterAudioListener");
            auto& xf = listener.GetComponent<TransformComponent>();
            xf.Translation = { 0.0f, -1.5f, 0.0f }; // 3.5m underwater
            listener.RecomputeWorldTransform();
            auto& alc = listener.AddComponent<AudioListenerComponent>();
            alc.Active = true;

            SceneAudioBridge::OnRuntimeStart(scene);
            SceneAudioBridge::OnUpdate(scene, Timestep(0.016f), nullptr);
            ok &= Check(std::abs(SceneAudioBridge::GetListenerUnderwaterDepth(scene) - 3.5f) < 0.05f,
                        "SceneAudioBridge should report exact listener underwater depth (3.5m)");
            ok &= Check(std::abs(SceneAudioBridge::GetListenerWaterFlowSpeed(scene) - 5.0f) < 0.05f,
                        "SceneAudioBridge should report water flow speed (5.0 m/s)");

            xf.Translation.y = 4.0f; // Above surface
            listener.RecomputeWorldTransform();
            SceneAudioBridge::OnUpdate(scene, Timestep(0.016f), nullptr);
            ok &= Check(SceneAudioBridge::GetListenerUnderwaterDepth(scene) == 0.0f,
                        "SceneAudioBridge should clear underwater depth when listener surfaces");
            SceneAudioBridge::OnRuntimeStop(scene);
            WorldQueryRegistry::UnregisterAllProvidersForOwner(ownerId);
        }

        RHI::RHIShaderCompiler::Get().Shutdown();
        return ok;
    }

    struct BackendCaptureResult {
        bool Executed = false;
        bool Passed = true;
        std::vector<uint32_t> CausticsSplitFrame;
    };

    BackendCaptureResult RunGPUBackend(RHI::RHIType backend) {
        BackendCaptureResult res{};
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
            return res;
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
        } devGuard;

        res.Executed = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            res.Passed = false;
            return res;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        uint32_t width = 320u, height = 180u;
        RHI::RHITexture col, dep;
        auto allocTargets = [&](uint32_t w, uint32_t h) -> bool {
            col.Shutdown();
            dep.Shutdown();
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, "M48W2Col");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            return col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, "M48W2Dep"));
        };
        if (!Check(allocTargets(width, height), std::string(tag) + ": Failed creating render targets")) {
            res.Passed = false;
            return res;
        }

        auto bedPlane = RHI::RHIMesh::CreatePlane(80.0f, 80.0f, 8u, 8u);
        auto bedView = bedPlane ? bedPlane->CaptureView() : nullptr;
        auto waterGrid = RHI::RHIMesh::CreatePlane(64.0f, 64.0f, 32u, 32u);
        auto waterView = waterGrid ? waterGrid->CaptureView() : nullptr;
        if (!Check(bedView && waterView, std::string(tag) + ": Failed creating test meshes")) {
            res.Passed = false;
            return res;
        }

        RenderMeshRecord bedRec{};
        bedRec.NativeMesh = bedPlane;
        bedRec.NativeView = bedView;
        auto sandBedMat = MakeSolidPBRMaterial("M48W2SandBed", { 0.80f, 0.70f, 0.48f, 1.0f }, 0.85f, 0.0f);

        SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
        baseSettings.EnablePhysicalAtmosphere = true;
        baseSettings.EnableAsyncCompute = true;

        auto makeWaterWorld = [&](float causticsInt, float swellAmp, float stampX) {
            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.35f, 0.88f, 0.32f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.45f;
            sun.CastsShadows = false;
            w.DirectionalLight = sun;
            w.Wind.Enabled = 1u;
            w.Wind.GlobalDirAndSpeed = { 0.8f, 0.0f, 0.6f, 5.5f };

            RenderMeshInstance bed{};
            bed.EntityID = 10u; bed.StableUUID = 10ull;
            bed.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -2.2f, 0.0f));
            bed.PrevWorldTransform = bed.WorldTransform;
            w.EmplaceMeshInstance(bed, bedRec, sandBedMat.WorldRec);

            RenderWaterBody wb{};
            wb.Kind = RenderWaterBodyKind::Lake;
            wb.Flags = RenderWaterFlags::Visible | RenderWaterFlags::EnableFFT |
                       RenderWaterFlags::EnableReflections | RenderWaterFlags::EnableCaustics |
                       RenderWaterFlags::AffectsCameraUnderwater;
            wb.Position = { 0.0f, 0.0f, 0.0f };
            wb.BoundsMin = { -36.0f, -6.0f, -36.0f };
            wb.BoundsMax = { 36.0f, 6.0f, 36.0f };
            wb.DepthMeters = 4.0f;
            wb.SwellAmplitude = swellAmp;
            wb.SwellWavelength = 18.0f;
            wb.Choppiness = 0.5f;
            wb.CausticsIntensity = causticsInt;
            wb.ShorelineWetnessHeight = 0.55f;
            wb.NativeMesh = waterGrid;
            wb.NativeView = waterView;
            wb.HasMeshTransform = true;
            wb.MeshWorldTransform = glm::mat4(1.0f);
            wb.PrevMeshWorldTransform = glm::mat4(1.0f);
            w.WaterBodies.push_back(wb);

            RenderWaterWakeStamp st{};
            st.Position = { stampX, 0.0f, -3.0f };
            st.RadiusMeters = 1.4f;
            st.VelocityXZ = { 2.5f, 0.0f };
            st.Strength = 1.8f;
            st.TurbidityDeposit = 0.65f;
            st.Flags = 1u;
            w.WaterWakeStamps.push_back(st);
            return w;
        };

        PerspectiveCamera cam(60.0f, 16.0f / 9.0f, 0.1f, 500.0f);

        // 1. Multi-frame AsyncCompute FFT + SWE wake + Caustics + Graphics fallback & resize zero-leak
        SetCameraLookAt(cam, { 0.0f, 4.5f, -14.0f }, { 0.0f, -0.5f, 0.0f }, { 0.0f, 1.0f, 0.0f });
        for (int f = 0; f < 4; ++f) {
            RenderWorld w = makeWaterWorld(1.6f, 0.25f, static_cast<float>(f) * 0.5f);
            w.PrevSceneTime = static_cast<float>(f) * 0.016f;
            w.SceneTime = static_cast<float>(f + 1) * 0.016f;
            renderer.RenderWorldView(w, cam, &col, &dep, baseSettings, nullptr, {}, f == 0);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": AsyncCompute water simulation/caustics render failed");
        }
        const auto& diagAsync = renderer.GetDiagnostics().GetFrame();
        res.Passed &= Check(ContainsPass(diagAsync, "WaterSimulation"),
                            std::string(tag) + ": WaterSimulation pass missing");
        res.Passed &= Check(ContainsPass(diagAsync, "WaterCaustics"),
                            std::string(tag) + ": WaterCaustics pass missing");

        SceneRenderSettings gfxFallback = baseSettings;
        gfxFallback.EnableAsyncCompute = false;
        width = 256u; height = 144u;
        cam.SetPerspective(60.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        res.Passed &= Check(allocTargets(width, height), std::string(tag) + ": Resize target allocation failed");
        {
            RenderWorld wGfx = makeWaterWorld(1.4f, 0.22f, 2.0f);
            wGfx.SceneTime = 0.08f;
            renderer.RenderWorldView(wGfx, cam, &col, &dep, gfxFallback, nullptr, {}, true);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful() &&
                                ContainsPass(renderer.GetDiagnostics().GetFrame(), "WaterSimulation"),
                                std::string(tag) + ": Graphics queue fallback failed after resize");
        }

        width = 320u; height = 180u;
        res.Passed &= Check(allocTargets(width, height), std::string(tag) + ": Restore target allocation failed");

        // 2. Half-submerged camera split-line + caustics scene (captured for D3D12 <-> Vulkan PSNR)
        SetCameraLookAt(cam, { 0.0f, 0.03f, -10.0f }, { 0.0f, 0.05f, 4.0f }, { 0.0f, 1.0f, 0.0f });
        {
            RenderWorld wSplit = makeWaterWorld(1.5f, 0.22f, 0.0f);
            wSplit.SceneTime = 0.12f;
            renderer.RenderWorldView(wSplit, cam, &col, &dep, baseSettings, nullptr, {}, true);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Half-submerged split-line render failed");
            const auto& diagSplit = renderer.GetDiagnostics().GetFrame();
            res.Passed &= Check(ContainsPass(diagSplit, "UnderwaterCopy") && ContainsPass(diagSplit, "UnderwaterPost"),
                                std::string(tag) + ": Half-submerged lens must trigger UnderwaterCopy + UnderwaterPost");
            res.Passed &= Check(ReadbackRGBA8Texture(device, col, res.CausticsSplitFrame),
                                std::string(tag) + ": Split-line readback failed");
            const glm::vec3 topHalf = MeanRectRGB(res.CausticsSplitFrame, width, height, 60u, 10u, 260u, 60u);
            const glm::vec3 botHalf = MeanRectRGB(res.CausticsSplitFrame, width, height, 60u, 120u, 260u, 170u);
            const float topLum = 0.2126f * topHalf.r + 0.7152f * topHalf.g + 0.0722f * topHalf.b;
            const float botLum = 0.2126f * botHalf.r + 0.7152f * botHalf.g + 0.0722f * botHalf.b;
            res.Passed &= Check(std::abs(topLum - botLum) > 0.01f,
                                std::string(tag) + ": Half-submerged split-line should contrast air above vs submerged water below");
        }

        // 3. Deep underwater looking up toward Snell's window
        SetCameraLookAt(cam, { 0.0f, -2.0f, -6.0f }, { 0.0f, 1.5f, 2.0f }, { 0.0f, 1.0f, 0.0f });
        {
            RenderWorld wDeep = makeWaterWorld(1.2f, 0.18f, 0.0f);
            wDeep.SceneTime = 0.16f;
            renderer.RenderWorldView(wDeep, cam, &col, &dep, baseSettings, nullptr, {}, true);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful() &&
                                ContainsPass(renderer.GetDiagnostics().GetFrame(), "UnderwaterPost"),
                                std::string(tag) + ": Fully submerged Snell's window render failed");
            std::vector<uint32_t> pxDeep;
            res.Passed &= Check(ReadbackRGBA8Texture(device, col, pxDeep),
                                std::string(tag) + ": Deep underwater readback failed");
            const glm::vec3 center = MeanRectRGB(pxDeep, width, height, 120u, 60u, 200u, 120u);
            res.Passed &= Check(center.g + center.b > 0.02f,
                                std::string(tag) + ": Underwater view produced pitch black image");
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        res.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": validation error count increased (" +
                                std::to_string(valEnd - valStart) + ")");
        return res;
    }
} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") runGpu = false;
        else if (std::string_view(argv[i]) == "--gpu") runCpu = false;
    }

    if (runCpu) {
        if (!RunCPUChecks()) {
            std::cerr << "[FAIL] KiteM48WaterDynamicsAndUnderwaterTests CPU checks failed.\n";
            return 1;
        }
        std::cout << "[PASS] KiteM48WaterDynamicsAndUnderwaterTests CPU contracts passed.\n";
    }

    if (runGpu) {
        const auto d3d = RunGPUBackend(RHI::RHIType::Direct3D12);
        const auto vk = RunGPUBackend(RHI::RHIType::Vulkan);
        bool ok = d3d.Passed && vk.Passed;
        ok &= Check(d3d.Executed || vk.Executed, "At least one GPU backend must execute");
        if (d3d.Executed && vk.Executed && !d3d.CausticsSplitFrame.empty() && !vk.CausticsSplitFrame.empty()) {
            const double psnr = ComputePSNRRGBA8(d3d.CausticsSplitFrame, vk.CausticsSplitFrame);
            std::cout << "[INFO] D3D12 <-> Vulkan M48 Water Dynamics + Underwater PSNR = " << psnr << " dB\n";
            ok &= Check(psnr >= 35.0, "D3D12 and Vulkan underwater + caustics PSNR fell below 35 dB");
        }
        if (!ok) {
            std::cerr << "[FAIL] KiteM48WaterDynamicsAndUnderwaterTests GPU checks failed.\n";
            return 1;
        }
        std::cout << "[PASS] KiteM48WaterDynamicsAndUnderwaterTests GPU suite passed.\n";
    }
    return 0;
}
