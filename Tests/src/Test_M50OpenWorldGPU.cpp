#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/StaticHLODResources.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include "Test_M50Readback.hpp"
#include <iostream>
#include <stdexcept>

using namespace Kite;
using namespace Kite::RHI;
namespace {
    void Require(bool pass, const std::string& why) {
        if (!pass) throw std::runtime_error(why);
    }

    void Reference(RenderWorld& world, const HLODBakeRequest& req, glm::mat4 view) {
        for (const auto& s : req.Sources) if (s.Surface == HLODSurface::Opaque) {
            auto& mesh = world.MeshTable.emplace_back();
            mesh.NativeMesh = std::make_shared<RHIMesh>();
            std::vector<RHIVertex3D> vertices;
            for (const auto& v : s.Vertices) vertices.push_back({v.Position,v.Normal,v.Tangent,v.UV});
            Require(mesh.NativeMesh->Init(vertices,s.Indices,"Detail"),"reference upload");
            mesh.NativeView = mesh.NativeMesh->CaptureView();
            RHIMaterialDesc desc;
            desc.Name = "Static detail";
            desc.CullMode = CullMode::None;
            desc.BaseColor = glm::vec4(s.LinearColor,1);
            desc.Roughness = s.Roughness;
            desc.Metallic = s.Metallic;
            auto& mat = world.MaterialTable.emplace_back();
            mat.PatternMode = 3;
            mat.ContentRevision = 1;
            mat.RHIMaterialAsset = std::make_shared<RHIMaterial>(desc);
            mat.AlbedoColor = desc.BaseColor;
            auto& m = world.Meshes.emplace_back();
            m.EntityID = uint32_t(s.Member.Entity);
            m.StableUUID = m.EntityID;
            m.MeshIndex = m.MaterialIndex = uint32_t(world.Meshes.size()-1);
            auto local = s.Model;
            local[3] -= glm::dvec4(req.Origin,0);
            m.WorldTransform = m.PrevWorldTransform = view * glm::mat4(local);
        }
    }

    void Compare(const HLODBakeRequest& req, const HLODBakeResult& product) {
        auto& device = RHIDevice::Get();
        RHISceneRenderer renderer;
        Require(renderer.Init(device,false),"renderer init");
        struct Shutdown {
            RHISceneRenderer& Renderer;
            ~Shutdown() { RHIDevice::Get().WaitIdle(); Renderer.Shutdown(); }
        } shutdown{renderer};
        constexpr uint32_t width = 1920, height = 1080;
        RHITexture color, depth;
        auto desc = RHITextureDesc::RenderTarget2D(width,height,RHITextureFormat::RGBA8_UNORM,"HLOD");
        desc.Usage = desc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        Require(color.Init(desc) && depth.Init(RHITextureDesc::DepthStencil2D(
            width,height,RHITextureFormat::D32_FLOAT,"Depth")), "targets");
        PerspectiveCamera camera(60.0f,float(width)/height,0.1f,1000.f);
        camera.SetViewMatrix(glm::mat4(1),glm::vec3(0));
        auto settings = TestSupport::MakeMinimalRenderSettings();
        settings.EnableBindlessMaterials = true;
        settings.EnableClusteredLighting = true;
        RenderWorld detail, proxy;
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.3f,0.3f,1));
        sun.Intensity = 2;
        sun.AmbientIntensity = 0.3f;
        sun.CastsShadows = false;
        detail.DirectionalLight = proxy.DirectionalLight = sun;
        glm::mat4 view(1);
        view[3] = {-72,-32,-req.SwitchMeters,1};
        Reference(detail,req,view);
        StaticHLODResources resource;
        const auto& p = product.Proxy;
        std::array<std::span<const uint8_t>,3> pages;
        std::string error;
        const auto& bytes = product.Files.at(p.Path());
        Require(!resource.Upload(bytes,pages,error) && !resource.Ready(),"missing atlas");
        for (size_t i=0;i<3;++i) pages[i] = product.Files.at(p.PagePath(i));
        Require(resource.Upload(bytes,pages,error),error);
        Require(device.WaitIdle() && resource.Append(proxy,100,100,view),"proxy ready");
        auto render = [&](RenderWorld& world) {
            std::vector<uint32_t> pixels;
            for (int i=0; i<3; ++i) {
                renderer.RenderWorldView(world,camera,&color,&depth,settings,nullptr,{},i==0);
                Require(device.WaitIdle() && renderer.WasLastRenderSuccessful(),"render");
            }
            Require(ReadbackFrameTexture(device,color,pixels),"readback");
            return pixels;
        };
        auto full = render(detail);
        auto low = render(proxy);
        size_t intersection = 0, total = 0;
        double sum = 0;
        for (size_t i=0; i<full.size(); ++i) {
            bool a = full[i] != full.front(), b = low[i] != low.front();
            if (!a && !b) continue;
            intersection += a && b;
            ++total;
            for (int shift : {0,8,16})
                sum += std::abs(int((full[i]>>shift)&255) - int((low[i]>>shift)&255));
        }
        const double iou = double(intersection) / std::max<size_t>(1,total);
        const double mae = sum / (3.0 * 255 * std::max<size_t>(1,total));
        std::cout << "M50-26 pixels=" << total << " iou=" << iou << " mae=" << mae
                  << " center=" << std::hex << full[540*width+840] << "/" << low[540*width+840]
                  << " right=" << full[540*width+1080] << "/" << low[540*width+1080] << std::dec << std::endl;
        Require(total > 90000 && total < 125000 && iou >= 0.98 && mae <= 0.05 &&
                full[540*width+840] != full[540*width+1080] &&
                p.ErrorMeters * req.FocalPixels / req.SwitchMeters <= 2, "proxy image gates");
    }
}

void CheckProxyGPU(std::string_view backend, const HLODBakeRequest& request, const HLODBakeResult& product) {
        Require(backend == "D3D12" || backend == "Vulkan","unknown RHI");
        auto& device = RHIDevice::Get();
        RHIDeviceDesc desc{};
        desc.PreferredBackend = backend == "Vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableValidation = true;
        Require(device.Init(desc), "headless RHI init");
        struct Cleanup {
            ~Cleanup() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().Shutdown();
            }
        } cleanup;
        Require(RHIShaderCompiler::Get().Init(), "compiler init");
        const auto errors = GetRHIValidationErrorCount();
        Compare(request,product);
        Require(errors == GetRHIValidationErrorCount(),"RHI validation error");
        std::cout << "M50-26 " << backend << " PASS\n";
}
