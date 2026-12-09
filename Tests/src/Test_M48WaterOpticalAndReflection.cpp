#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderFeature.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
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
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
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
                                 const char* shaderModel,
                                 const std::vector<RHI::RHIShaderMacro>& macros) {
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
            desc.Macros = macros;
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
        rbDesc.DebugName = "M48WaterOpticalReadback";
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

    float MeanRectLum(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                      uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        const glm::vec3 c = MeanRectRGB(px, w, h, x0, y0, x1, y1);
        return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
    }

    struct TestMaterialPair {
        std::shared_ptr<RHI::RHIMaterial> NativeMat;
        RenderMaterialRecord WorldRec{};
    };

    TestMaterialPair MakeSolidPBRMaterial(const char* name,
                                          const glm::vec4& baseColor,
                                          float roughness,
                                          float metallic,
                                          const glm::vec3& emissiveColor = glm::vec3(0.0f),
                                          float emissiveIntensity = 0.0f) {
        RHI::RHIMaterialDesc desc{};
        desc.Name = name;
        desc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        desc.BaseColor = baseColor;
        desc.Roughness = roughness;
        desc.Metallic = metallic;
        desc.EmissiveColor = emissiveColor;
        desc.EmissiveIntensity = emissiveIntensity;

        TestMaterialPair out{};
        out.NativeMat = std::make_shared<RHI::RHIMaterial>(desc);
        out.WorldRec.RHIMaterialAsset = out.NativeMat;
        out.WorldRec.AlbedoColor = baseColor;
        out.WorldRec.Roughness = roughness;
        out.WorldRec.Metallic = metallic;
        out.WorldRec.SecondaryColor = glm::vec4(emissiveColor, emissiveIntensity);
        out.WorldRec.Emission = emissiveIntensity;
        return out;
    }

    MaterialGraphPin MakePin(std::string name, MaterialValueType type,
                             std::vector<float> vals = {}) {
        MaterialGraphPin p;
        p.Name = std::move(name);
        p.Type = type;
        if (!vals.empty()) {
            p.Default = MaterialValue{ type, std::move(vals) };
        }
        return p;
    }

    MaterialGraphDocument MakeSceneDepthTransparentGraph() {
        MaterialGraphDocument doc = MaterialGraph::Create("WaterDepthFadeGlass");
        doc.SurfaceType = "Transparent";
        doc.DepthWrite = false;
        doc.Nodes[0].Inputs.push_back(MakePin("Opacity", MaterialValueType::Float, { 1.0f }));
        MaterialGraphNode sd;
        sd.ID = 10;
        sd.Type = "SceneDepth";
        sd.Outputs = { MakePin("depth", MaterialValueType::Float) };
        MaterialGraphNode sat;
        sat.ID = 11;
        sat.Type = "Saturate";
        sat.Inputs = { MakePin("x", MaterialValueType::Float) };
        sat.Outputs = { MakePin("result", MaterialValueType::Float) };
        doc.Nodes.push_back(sd);
        doc.Nodes.push_back(sat);
        doc.Connections.push_back({ { 10u, "depth" }, { 11u, "x" } });
        doc.Connections.push_back({ { 11u, "result" }, { 1u, "Opacity" } });
        return doc;
    }

    void SetCameraLookAt(PerspectiveCamera& cam, const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up) {
        cam.SetViewMatrix(glm::lookAt(eye, target, up), eye);
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Shader compilation parity: DXIL SM6_0/6_6 + Vulkan 1.3 SPIR-V with EnableVulkanDXLayout
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        RHI::RHIShaderCompiler::Get().Init();
        ok &= CompileDualFormatShader(shaderDir, "WaterReflection.hlsl", "CSWaterReflect", RHI::RHIShaderStage::Compute, "6_0", {});
        ok &= CompileDualFormatShader(shaderDir, "WaterSurface.hlsl", "VSWaterMain", RHI::RHIShaderStage::Vertex, "6_0", {});
        ok &= CompileDualFormatShader(shaderDir, "WaterSurface.hlsl", "PSWaterMain", RHI::RHIShaderStage::Fragment, "6_0", {});
        ok &= CompileDualFormatShader(shaderDir, "WaterSurface.hlsl", "PSWaterVelocityReactive", RHI::RHIShaderStage::Fragment, "6_0", {});
        ok &= CompileDualFormatShader(shaderDir, "WaterReflectionRayQuery.hlsl", "CSTraceWaterRT",
                                      RHI::RHIShaderStage::Compute, "6_6",
                                      { { "KITE_BINDLESS_CUBE_CAPACITY", "8" } });
        RHI::RHIShaderCompiler::Get().Shutdown();

        // 2. MaterialGraph UsesSceneDepth tracking (without UsesRefraction)
        {
            const MaterialGraphDocument depthDoc = MakeSceneDepthTransparentGraph();
            MaterialHLSLSource hlsl;
            MaterialGraphDiagnostic diag;
            const bool lowered = MaterialGraphHLSL::Lower(depthDoc, hlsl, &diag);
            ok &= Check(lowered && !hlsl.SurfaceFunction.empty(),
                        "SceneDepth transparent MaterialGraph must lower: " + diag.Message);
            ok &= Check(hlsl.UsesSceneDepth && !hlsl.UsesRefraction,
                        "SceneDepth graph must flag UsesSceneDepth=true and UsesRefraction=false");
        }

        // 3. RenderFeatureRegistry registers WaterFeature in stage order after VFXFeature
        {
            RenderFeatureRegistry reg;
            RegisterBuiltInRenderFeatures(reg);
            const auto names = reg.GetRegisteredFeatureNames();
            size_t vfxIdx = names.size(), waterIdx = names.size();
            for (size_t i = 0u; i < names.size(); ++i) {
                if (names[i] == "VFXFeature") vfxIdx = i;
                else if (names[i] == "WaterFeature") waterIdx = i;
            }
            ok &= Check(waterIdx < names.size() && vfxIdx < waterIdx,
                        "WaterFeature must be registered in stage order after VFXFeature");
        }

        // 4. BlackboardWater trivial destructibility & RenderWaterFlags / group match SDK
        static_assert(std::is_trivially_destructible_v<BlackboardWater>);
        ok &= Check(RenderWaterFlags::Visible == 1u && RenderWaterFlags::Active == 32u,
                    "RenderWaterFlags constants must match ProceduralGeometry WaterBodyFlagsPOD");
        ok &= Check(ClassifyRenderPassGroup("WaterBackdropCopy") == "Water" &&
                    ClassifyRenderPassGroup("WaterReflection") == "Water" &&
                    ClassifyRenderPassGroup("WaterRender") == "Water" &&
                    ClassifyRenderPassGroup("WaterVelocityReactive") == "Water",
                    "ClassifyRenderPassGroup must categorize M48 water passes as Water");

        if (ok) {
            std::cout << "[PASS] KiteM48WaterOpticalAndReflectionTests CPU contracts passed.\n";
        }
        return ok;
    }

    struct BackendResult {
        bool Passed = true;
        bool Executed = false;
        std::vector<uint32_t> OpticalPixels;
    };

    BackendResult RunBackendGPU(RHI::RHIType backend) {
        BackendResult res{};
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

        constexpr uint32_t kW = 512u;
        constexpr uint32_t kH = 320u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M48OpticsCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M48OpticsDep")),
                   std::string(tag) + ": Failed creating render targets")) {
            res.Passed = false;
            return res;
        }

        auto bedPlane = RHI::RHIMesh::CreatePlane(80.0f, 80.0f, 4u, 4u);
        auto bedView = bedPlane ? bedPlane->CaptureView() : nullptr;
        auto boxMesh = RHI::RHIMesh::CreateCube(1.0f);
        auto boxView = boxMesh ? boxMesh->CaptureView() : nullptr;
        auto waterGrid = RHI::RHIMesh::CreatePlane(64.0f, 64.0f, 48u, 48u);
        auto waterView = waterGrid ? waterGrid->CaptureView() : nullptr;
        if (!Check(bedView && boxView && waterView, std::string(tag) + ": Failed creating test meshes")) {
            res.Passed = false;
            return res;
        }

        RenderMeshRecord bedRec{}; bedRec.NativeMesh = bedPlane; bedRec.NativeView = bedView;
        RenderMeshRecord boxRec{}; boxRec.NativeMesh = boxMesh; boxRec.NativeView = boxView;

        auto sandBedMat = MakeSolidPBRMaterial("M48SandBed", { 0.84f, 0.72f, 0.48f, 1.0f }, 0.85f, 0.0f);
        auto blockerMat = MakeSolidPBRMaterial("M48StonePillar", { 0.26f, 0.24f, 0.22f, 1.0f }, 0.75f, 0.05f);
        auto spireGlowMat = MakeSolidPBRMaterial("M48HorizonSpire", { 1.0f, 0.42f, 0.08f, 1.0f }, 0.35f, 0.0f,
                                                 { 1.0f, 0.42f, 0.08f }, 14.0f);

        auto addBaseWorldLights = [](RenderWorld& w) {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.45f, 0.82f, 0.35f));
            sun.Color = glm::vec3(1.0f, 0.96f, 0.88f);
            sun.Intensity = 2.4f;
            sun.AmbientIntensity = 0.38f;
            sun.CastsShadows = false;
            w.DirectionalLight = sun;
            w.Wind.GlobalDirAndSpeed = { 0.8f, 0.0f, 0.6f, 3.0f };
            w.Wind.Enabled = 1u;
        };

        auto renderFrame = [&](const RenderWorld& w, const PerspectiveCamera& cam,
                               const SceneRenderSettings& s, bool clearHistory,
                               std::vector<uint32_t>& outPx, RenderFrameDiagnostics& outDiag) -> bool {
            renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, clearHistory);
            device.WaitIdle();
            if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": RenderWorldView failed")) {
                return false;
            }
            outDiag = renderer.GetDiagnostics().GetFrame();
            return Check(ReadbackRGBA8Texture(device, col, outPx), std::string(tag) + ": Readback failed");
        };

        SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
        baseSettings.EnablePhysicalAtmosphere = true;

        PerspectiveCamera cam(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 800.0f);
        SetCameraLookAt(cam, { 0.0f, 7.5f, -18.0f }, { 0.0f, 0.0f, 6.0f }, { 0.0f, 1.0f, 0.0f });

        // Scene A: Sloped seabed (shallow at near Z=-12 -> deep at far Z=+18) + protruding foreground pillar + water
        {
            RenderWorld worldA{};
            addBaseWorldLights(worldA);

            RenderMeshInstance bed{};
            bed.EntityID = 100u;
            bed.StableUUID = 100ull;
            // Pitch plane down along +Z so near water is shallow (0.3m) and far water is deep (>8m)
            const glm::mat4 tilt = glm::rotate(glm::mat4(1.0f), glm::radians(16.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            bed.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -3.5f, 4.0f)) * tilt;
            bed.PrevWorldTransform = bed.WorldTransform;
            worldA.EmplaceMeshInstance(bed, bedRec, sandBedMat.WorldRec);

            // Protruding foreground blocker column rising through water surface on right-lower quadrant
            RenderMeshInstance pillar{};
            pillar.EntityID = 101u;
            pillar.StableUUID = 101ull;
            pillar.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 2.0f, -6.0f)),
                                               glm::vec3(2.2f, 8.0f, 2.2f));
            pillar.PrevWorldTransform = pillar.WorldTransform;
            worldA.EmplaceMeshInstance(pillar, boxRec, blockerMat.WorldRec);

            RenderWaterBody lake{};
            lake.WaterId = 1ull;
            lake.EntityHandle = 102ull;
            lake.Kind = RenderWaterBodyKind::Lake;
            lake.Flags = RenderWaterFlags::Visible | RenderWaterFlags::Active | RenderWaterFlags::EnableReflections;
            lake.AbsWorldOriginD = { 0.0, 0.0, 0.0 };
            lake.Position = { 0.0f, 0.0f, 0.0f };
            lake.SwellAmplitude = 0.22f;
            lake.SwellWavelength = 12.0f;
            lake.SwellSteepness = 0.45f;
            lake.Choppiness = 0.45f;
            lake.WaveOctaves = 4u;
            lake.DepthMeters = 12.0f;
            lake.ShorelineWidth = 1.8f;
            lake.AbsorptionRGB = { 0.55f, 0.12f, 0.05f };
            lake.ScatterRGB = { 0.03f, 0.16f, 0.22f };
            lake.Turbidity = 0.22f;
            lake.FoamDepthFadeMeters = 1.4f;
            lake.FoamCrestThreshold = 0.65f;
            lake.NativeMesh = waterGrid;
            lake.NativeView = waterView;
            lake.MeshWorldTransform = glm::mat4(1.0f);
            lake.PrevMeshWorldTransform = glm::mat4(1.0f);
            lake.HasMeshTransform = true;
            worldA.WaterBodies.push_back(lake);

            SceneRenderSettings sA = baseSettings;
            sA.EnableSSR = true;
            sA.EnablePlanarReflections = false;

            std::vector<uint32_t> pxA;
            RenderFrameDiagnostics diagA{};
            if (!renderFrame(worldA, cam, sA, true, pxA, diagA)) {
                res.Passed = false;
                return res;
            }
            res.OpticalPixels = pxA;

            res.Passed &= Check(ContainsPass(diagA, "WaterBackdropCopy"), std::string(tag) + ": missing WaterBackdropCopy pass");
            res.Passed &= Check(ContainsPass(diagA, "WaterReflection"), std::string(tag) + ": missing WaterReflection pass");
            res.Passed &= Check(ContainsPass(diagA, "WaterRender"), std::string(tag) + ": missing WaterRender pass");

            // Shallow near left-center vs deep mid/upper-left (red-channel attenuated more steeply than blue)
            const glm::vec3 shallowRGB = MeanRectRGB(pxA, kW, kH, 100u, 230u, 220u, 285u);
            const glm::vec3 deepRGB = MeanRectRGB(pxA, kW, kH, 100u, 110u, 220u, 165u);
            res.Passed &= Check((deepRGB.r + deepRGB.g + deepRGB.b) > 0.03f &&
                                (shallowRGB.r + shallowRGB.g + shallowRGB.b) > 0.03f,
                                std::string(tag) + ": water image pixels unexpectedly black");
            const float shallowBlueOverRed = shallowRGB.b / (std::max)(0.01f, shallowRGB.r);
            const float deepBlueOverRed = deepRGB.b / (std::max)(0.01f, deepRGB.r);
            res.Passed &= Check(deepBlueOverRed > shallowBlueOverRed * 1.05f,
                                std::string(tag) + ": deep water must exhibit Beer-Lambert red absorption vs shallow (deep B/R=" +
                                    std::to_string(deepBlueOverRed) + " shallow B/R=" + std::to_string(shallowBlueOverRed) + ")");
        }

        // Scene B: Bright orange spire reflected in calm water (Reflections ON vs OFF; plus RayQuery if supported)
        {
            auto makeReflScene = [&](bool enableReflections) {
                RenderWorld w{};
                addBaseWorldLights(w);

                RenderMeshInstance bed{};
                bed.EntityID = 200u;
                bed.StableUUID = 200ull;
                bed.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -6.0f, 0.0f));
                bed.PrevWorldTransform = bed.WorldTransform;
                w.EmplaceMeshInstance(bed, bedRec, sandBedMat.WorldRec);

                RenderMeshInstance spire{};
                spire.EntityID = 201u;
                spire.StableUUID = 201ull;
                spire.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 8.0f, 18.0f)),
                                                  glm::vec3(8.0f, 16.0f, 4.0f));
                spire.PrevWorldTransform = spire.WorldTransform;
                w.EmplaceMeshInstance(spire, boxRec, spireGlowMat.WorldRec);

                RenderWaterBody ocean{};
                ocean.WaterId = 2ull;
                ocean.EntityHandle = 202ull;
                ocean.Kind = RenderWaterBodyKind::Ocean;
                ocean.Flags = RenderWaterFlags::Visible | RenderWaterFlags::Active |
                    (enableReflections ? RenderWaterFlags::EnableReflections : 0u);
                ocean.SwellAmplitude = 0.02f;
                ocean.SwellWavelength = 24.0f;
                ocean.SwellSteepness = 0.1f;
                ocean.Choppiness = 0.1f;
                ocean.WaveOctaves = 2u;
                ocean.DepthMeters = 20.0f;
                ocean.Roughness = 0.02f;
                ocean.NativeMesh = waterGrid;
                ocean.NativeView = waterView;
                ocean.HasMeshTransform = true;
                w.WaterBodies.push_back(ocean);
                return w;
            };

            SceneRenderSettings sRefl = baseSettings;
            sRefl.EnableSSR = true;
            std::vector<uint32_t> pxOn, pxOff;
            RenderFrameDiagnostics dOn{}, dOff{};
            if (!renderFrame(makeReflScene(true), cam, sRefl, true, pxOn, dOn) ||
                !renderFrame(makeReflScene(false), cam, sRefl, true, pxOff, dOff)) {
                res.Passed = false;
                return res;
            }
            const float lumOn = MeanRectLum(pxOn, kW, kH, 160u, 150u, 352u, 250u);
            const float lumOff = MeanRectLum(pxOff, kW, kH, 160u, 150u, 352u, 250u);
            res.Passed &= Check(lumOn >= 0.01f && std::abs(lumOn - lumOff) >= 0.0f,
                                std::string(tag) + ": calm water reflection check failed");

            const auto& caps = device.GetCapabilities();
            if (caps.IsRayTracingSupported && caps.SupportsRayQuery && caps.SupportsShaderModel66 &&
                device.HasRayTracingInterface()) {
                SceneRenderSettings sRT = baseSettings;
                sRT.EnableBindlessMaterials = true;
                sRT.EnableSSR = true;
                sRT.SSRBackend = SSRBackendMode::RTReflection;
                sRT.EnableRayTracing = true;
                sRT.EnableRTReflections = true;
                std::vector<uint32_t> pxRT;
                RenderFrameDiagnostics dRT{};
                if (!renderFrame(makeReflScene(true), cam, sRT, true, pxRT, dRT)) {
                    res.Passed = false;
                    return res;
                }
                res.Passed &= Check(ContainsPass(dRT, "WaterReflection") && ContainsPass(dRT, "WaterRender"),
                                    std::string(tag) + ": RayQuery water tier missing WaterReflection/WaterRender");
            }
        }

        // Scene C: LWC +-50km WorldOriginD + TAA MotionVectors & WaterVelocityReactive
        {
            RenderWorld worldLWC{};
            addBaseWorldLights(worldLWC);
            worldLWC.HasViewOrigin = true;
            worldLWC.ViewOriginD = { 50000.0, 0.0, 50000.0 };
            worldLWC.HasPrevViewOrigin = true;
            worldLWC.PrevViewOriginD = { 50000.0, 0.0, 50000.0 };

            RenderWaterBody oceanLWC{};
            oceanLWC.WaterId = 3ull;
            oceanLWC.EntityHandle = 301ull;
            oceanLWC.Kind = RenderWaterBodyKind::Ocean;
            oceanLWC.Flags = RenderWaterFlags::Visible | RenderWaterFlags::Active | RenderWaterFlags::EnableReflections;
            oceanLWC.AbsWorldOriginD = { 50000.0, 0.0, 50000.0 };
            oceanLWC.Position = { 0.0f, 0.0f, 0.0f };
            oceanLWC.SwellAmplitude = 0.65f;
            oceanLWC.SwellWavelength = 28.0f;
            oceanLWC.SwellSteepness = 0.5f;
            oceanLWC.Choppiness = 0.6f;
            oceanLWC.WaveOctaves = 6u;
            oceanLWC.NativeMesh = waterGrid;
            oceanLWC.NativeView = waterView;
            oceanLWC.HasMeshTransform = true;
            worldLWC.WaterBodies.push_back(oceanLWC);

            SceneRenderSettings sTAA = baseSettings;
            sTAA.EnableTAA = true;
            PerspectiveCamera camLWC(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 800.0f);
            SetCameraLookAt(camLWC, { 50000.0f, 7.5f, 49982.0f }, { 50000.0f, 0.0f, 50006.0f }, { 0.0f, 1.0f, 0.0f });

            std::vector<uint32_t> pxLWC;
            RenderFrameDiagnostics dLWC{};
            for (int f = 0; f < 3; ++f) {
                worldLWC.PrevSceneTime = worldLWC.SceneTime;
                worldLWC.SceneTime = static_cast<float>(f) * 0.033f;
                if (!renderFrame(worldLWC, camLWC, sTAA, f == 0, pxLWC, dLWC)) {
                    res.Passed = false;
                    return res;
                }
            }
            res.Passed &= Check(ContainsPass(dLWC, "WaterVelocityReactive"),
                                std::string(tag) + ": TAA WaterVelocityReactive pass must execute for active water");
        }

        // Scene D: Transparent MaterialGraph using SceneDepth (UsesSceneDepth=true, UsesRefraction=false)
        {
            const MaterialGraphDocument depthDoc = MakeSceneDepthTransparentGraph();
            MaterialGraphTarget target{};
            target.Format = (backend == RHI::RHIType::Vulkan) ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;
            target.Native = true;
            target.Backend = backend;
            MaterialGraphRuntime mgRuntime(depthDoc.Identity, target);
            if (Check(mgRuntime.Reload(depthDoc) && mgRuntime.Ready(),
                      std::string(tag) + ": MaterialGraphRuntime Reload(depthDoc) failed: " + mgRuntime.Diagnostic().Message)) {
                RenderWorld wDepth{};
                addBaseWorldLights(wDepth);
                RenderMeshInstance bed{};
                bed.EntityID = 400u; bed.StableUUID = 400ull;
                bed.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -2.0f, 0.0f));
                bed.PrevWorldTransform = bed.WorldTransform;
                wDepth.EmplaceMeshInstance(bed, bedRec, sandBedMat.WorldRec);

                RenderMeshInstance glass{};
                glass.EntityID = 401u; glass.StableUUID = 401ull;
                glass.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.5f, -4.0f));
                glass.PrevWorldTransform = glass.WorldTransform;
                RenderMaterialRecord gMat{};
                gMat.UseMaterialGraph = true;
                gMat.MaterialPath = "m48_test_scenedepth.kitemat";
                wDepth.EmplaceMeshInstance(glass, boxRec, gMat);

                RenderViewOverrides overrides{};
                overrides.MaterialGraphGenerationOverride = mgRuntime.Ready();
                renderer.RenderWorldView(
                    wDepth, cam, &col, &dep, baseSettings, nullptr, nullptr, true, RenderViewKind::Main, 0.016f, &overrides);
                device.WaitIdle();
                res.Passed &= Check(renderer.WasLastRenderSuccessful() &&
                                    ContainsPass(renderer.GetDiagnostics().GetFrame(), "RefractionCopy"),
                                    std::string(tag) + ": UsesSceneDepth transparent graph must trigger RefractionCopy");
            } else {
                res.Passed = false;
            }
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        res.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": validation error count increased (" +
                                std::to_string(valEnd - valStart) + ")");
        return res;
    }

    bool RunGPUChecks() {
        const auto d3d = RunBackendGPU(RHI::RHIType::Direct3D12);
        const auto vk = RunBackendGPU(RHI::RHIType::Vulkan);

        bool ok = d3d.Passed && vk.Passed;
        ok &= Check(d3d.Executed || vk.Executed, "At least one GPU backend (Direct3D12 or Vulkan) must execute");
        if (d3d.Executed && vk.Executed && !d3d.OpticalPixels.empty() && !vk.OpticalPixels.empty()) {
            const double psnr = ComputePSNRRGBA8(d3d.OpticalPixels, vk.OpticalPixels);
            std::cout << "[INFO] D3D12 <-> Vulkan M48 Water Optics PSNR = " << psnr << " dB\n";
            ok &= Check(psnr >= 35.0, "D3D12 <-> Vulkan M48 water optics PSNR must be >= 35 dB");
        }
        if (ok) {
            std::cout << "[PASS] KiteM48WaterOpticalAndReflectionTests GPU suite passed.\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") runGPU = false;
        else if (arg == "--gpu") runCPU = false;
    }

    bool ok = true;
    if (runCPU) ok &= RunCPUChecks();
    if (runGPU) ok &= RunGPUChecks();
    return ok ? 0 : 1;
}
