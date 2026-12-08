#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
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

    RHI::RHIResourceLayout GetTextureLayout(RHI::RHIDevice& device, RHI::RHITexture& tex) {
        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        return state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M46ReadbackRGBA8";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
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

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        const uint32_t exp = (h >> 10u) & 0x1Fu;
        const uint32_t mant = h & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                uint32_t m = mant;
                uint32_t e = 127u - 14u;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1u;
                    --e;
                }
                bits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    bool ReadbackRGBA16FTexture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<glm::vec4>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 8u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M46ReadbackRGBA16F";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(srcBytes + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint16_t* p = row + static_cast<size_t>(x) * 4u;
                outPixels[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(p[0]), HalfToFloat(p[1]), HalfToFloat(p[2]), HalfToFloat(p[3]));
            }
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

    SceneRenderSettings MakeSkyOnlySettings(bool enableToneMapping) {
        SceneRenderSettings s{};
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        s.EnableBindlessMaterials = true;
        s.EnableSkybox = true;
        s.EnablePhysicalAtmosphere = true;
        s.EnableDynamicSkyIBL = false;
        s.EnableVolumetricClouds = false;
        s.EnableVolumetricFog = false;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableBloom = false;
        s.EnableTAA = false;
        s.EnableFXAA = false;
        s.EnableAutoExposure = false;
        s.EnableToneMapping = enableToneMapping;
        s.ToneMappingMode = 0;
        s.Exposure = 1.0f;
        return s;
    }

    RenderWorld MakePhysicalSkyWorld(const glm::vec3& sunDir, float physicalSunRadius = 0.00462512f) {
        RenderWorld w{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(sunDir);
        sun.Color = { 1.0f, 0.98f, 0.92f };
        sun.Intensity = 1.0f;
        sun.AmbientIntensity = 0.28f;
        sun.CastsShadows = false;
        w.DirectionalLight = sun;

        w.Skybox.Authored = true;
        w.Skybox.Enabled = true;
        w.Skybox.EnvironmentLighting = true;
        w.Skybox.SyncWithSun = true;
        w.Skybox.Type = 2; // PhysicalAtmosphere
        w.Skybox.PhysicalSunAngularRadius = physicalSunRadius;
        w.Skybox.Intensity = 1.0f;
        w.Skybox.Exposure = 1.0f;
        w.Skybox.AerialPerspectiveDistanceKm = 32.0f;
        w.Skybox.AerialPerspectiveIntensity = 1.0f;
        w.Skybox.AtmosphericWeatherTurbidity = 1.0f;
        return w;
    }

    // Mirror exact CPU-side Horizon Latitude & SkyView UV equations verified in AtmosphereCommon.hlsli
    double CpuHorizonLatitude(double r, double groundR) {
        const double cosHoriz = std::clamp(groundR / std::max(r, groundR), 0.0, 1.0);
        return -std::acos(cosHoriz);
    }

    double CpuSkyViewLatFromV(double vCentered, double r, double groundR) {
        constexpr double kPi = 3.14159265358979323846;
        const double horizonLat = CpuHorizonLatitude(r, groundR);
        const double halfPi = kPi * 0.5;
        if (vCentered < 0.5) {
            const double coord = 1.0 - 2.0 * vCentered;
            return horizonLat - coord * coord * (horizonLat + halfPi);
        }
        const double coord = 2.0 * vCentered - 1.0;
        return horizonLat + coord * coord * (halfPi - horizonLat);
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Default SkyboxType & solar radius contract separation
        {
            SkyboxComponent sb{};
            ok &= Check(sb.Type == SkyboxType::PhysicalAtmosphere,
                        "CPU [C46-03]: SkyboxComponent::Type default must be PhysicalAtmosphere");
            RenderSkyboxData rsd{};
            ok &= Check(rsd.Type == static_cast<int>(SkyboxType::PhysicalAtmosphere),
                        "CPU [C46-03]: RenderSkyboxData::Type default must be PhysicalAtmosphere (2)");
            ok &= Check(std::abs(sb.SunSize - 0.045f) < 1e-6f,
                        "CPU [C46-03]: Procedural SunSize default must remain 0.045 rad");
            ok &= Check(std::abs(sb.PhysicalSunAngularRadius - 0.00462512f) < 1e-6f,
                        "CPU [C46-03]: PhysicalSunAngularRadius default must be 0.00462512 rad (~0.53 deg diameter)");
        }

        // 2. Horizon latitude & 108-row SkyView LUT upper-hemisphere coverage verification (C46-01)
        {
            const double groundR = 6360.0;
            const double r = groundR + 0.01; // 10 m altitude
            const double horizonLat = CpuHorizonLatitude(r, groundR);
            const double horizonDeg = horizonLat * (180.0 / 3.14159265358979323846);
            ok &= Check(horizonDeg > -0.25 && horizonDeg <= 0.0,
                        "CPU [C46-01]: horizonLat at 10m altitude must be ~ -0.10 deg, got " + std::to_string(horizonDeg));

            uint32_t rowsAboveHorizon = 0u;
            uint32_t rowsAboveZeroDeg = 0u;
            for (uint32_t row = 0u; row < 108u; ++row) {
                const double v = (static_cast<double>(row) + 0.5) / 108.0;
                const double lat = CpuSkyViewLatFromV(v, r, groundR);
                if (lat >= horizonLat) {
                    ++rowsAboveHorizon;
                }
                if (lat >= 0.0) {
                    ++rowsAboveZeroDeg;
                }
            }
            ok &= Check(rowsAboveHorizon == 54u && rowsAboveZeroDeg >= 50u,
                        "CPU [C46-01]: 192x108 SkyViewLUT must allocate all 54 upper rows above horizonLat (" +
                        std::to_string(rowsAboveHorizon) + " above horizonLat, " +
                        std::to_string(rowsAboveZeroDeg) + " above 0 deg)");
        }

        // 3. Round-trip serialization of PhysicalSunAngularRadius & Hillaire parameters via SceneSerializer (C46-03)
        {
            Scene srcScene;
            Entity e = srcScene.CreateEntity("PhysicalSky");
            auto& sb = e.AddComponent<SkyboxComponent>();
            sb.Type = SkyboxType::PhysicalAtmosphere;
            sb.EnvironmentLighting = true;
            sb.PhysicalSunAngularRadius = 0.0085f;
            sb.PlanetRadiusKm = 3390.0f; // Mars radius
            sb.AtmosphereHeightKm = 65.0f;
            sb.RayleighScattering = { 0.012f, 0.008f, 0.004f };
            sb.RayleighScaleHeightKm = 11.0f;
            sb.MieScattering = 0.009f;
            sb.MieExtinction = 0.012f;
            sb.MieScaleHeightKm = 2.5f;
            sb.MieAnisotropy = 0.72f;
            sb.OzoneAbsorption = { 0.0002f, 0.0004f, 0.0001f };
            sb.OzoneCenterKm = 30.0f;
            sb.OzoneWidthKm = 12.0f;
            sb.GroundAlbedo = { 0.45f, 0.22f, 0.12f };
            sb.AerialPerspectiveDistanceKm = 48.0f;
            sb.AerialPerspectiveIntensity = 1.35f;
            sb.AtmosphericWeatherTurbidity = 1.75f;

            SceneSerializer ser(&srcScene);
            const std::string data = ser.SerializeToString();
            ok &= Check(!data.empty(), "CPU [C46-03]: SceneSerializer::SerializeToString returned empty output");

            Scene dstScene;
            SceneSerializer deser(&dstScene);
            ok &= Check(deser.DeserializeFromString(data), "CPU [C46-03]: DeserializeFromString failed");

            auto view = dstScene.GetRegistry().view<SkyboxComponent>();
            ok &= Check(view.size() == 1u, "CPU [C46-03]: expected 1 deserialized SkyboxComponent");
            for (auto ent : view) {
                const auto& r = view.get<SkyboxComponent>(ent);
                ok &= Check(r.Type == SkyboxType::PhysicalAtmosphere, "CPU [C46-03]: Type mismatch");
                ok &= Check(std::abs(r.PhysicalSunAngularRadius - 0.0085f) < 1e-5f, "CPU [C46-03]: PhysicalSunAngularRadius mismatch");
                ok &= Check(std::abs(r.PlanetRadiusKm - 3390.0f) < 1e-2f, "CPU [C46-03]: PlanetRadiusKm mismatch");
                ok &= Check(std::abs(r.MieScattering - 0.009f) < 1e-5f, "CPU [C46-03]: MieScattering mismatch");
                ok &= Check(std::abs(r.AerialPerspectiveDistanceKm - 48.0f) < 1e-3f, "CPU [C46-03]: AerialPerspectiveDistanceKm mismatch");
                ok &= Check(std::abs(r.GroundAlbedo.r - 0.45f) < 1e-4f, "CPU [C46-03]: GroundAlbedo mismatch");
            }
        }

        if (ok) {
            std::cout << "[PASS] CPU M46 Atmosphere bugfix unit & persistence checks passed.\n";
        }
        return ok;
    }

    struct BackendCapture {
        std::vector<uint32_t> HorizonPixels;
        std::vector<glm::vec4> HorizonHDR;
        std::vector<uint32_t> SunPixels;
    };

    bool RunBackendGPU(RHI::RHIType backend, BackendCapture& outCap, bool injectImGuiStyleRootSigCollision) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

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

#ifdef _WIN32
        ID3D12RootSignature* imguiSimLinearRS = nullptr;
        ID3D12RootSignature* imguiSimPointRS = nullptr;
        if (injectImGuiStyleRootSigCollision && backend == RHI::RHIType::Direct3D12) {
            // Mirror ImGui_ImplDX12_CreateDeviceObjects() which creates pRootSignatureLinear
            // followed immediately by pRootSignatureNearest on static sampler (s0, space0, PIXEL).
            auto* d3dDev = static_cast<ID3D12Device*>(device.GetNRICore().GetDeviceNativeObject(device.GetNRIDevice()));
            if (!Check(d3dDev != nullptr, "Direct3D12: failed acquiring ID3D12Device*")) {
                device.Shutdown();
                return false;
            }
            D3D12_DESCRIPTOR_RANGE descRange{};
            descRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            descRange.NumDescriptors = 1;
            descRange.BaseShaderRegister = 0;
            descRange.RegisterSpace = 0;

            D3D12_ROOT_PARAMETER params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants.ShaderRegister = 0;
            params[0].Constants.RegisterSpace = 0;
            params[0].Constants.Num32BitValues = 16;
            params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges = &descRange;
            params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC ss{};
            ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            ss.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            ss.ShaderRegister = 0;
            ss.RegisterSpace = 0;
            ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_ROOT_SIGNATURE_DESC rsd{};
            rsd.NumParameters = 2;
            rsd.pParameters = params;
            rsd.NumStaticSamplers = 1;
            rsd.pStaticSamplers = &ss;
            rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

            ID3DBlob* blob = nullptr;
            if (D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) == S_OK && blob) {
                d3dDev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&imguiSimLinearRS));
                blob->Release();
                blob = nullptr;
            }
            ss.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
            if (D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) == S_OK && blob) {
                d3dDev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&imguiSimPointRS));
                blob->Release();
                blob = nullptr;
            }
            if (!Check(imguiSimLinearRS != nullptr && imguiSimPointRS != nullptr,
                       "Direct3D12: failed creating ImGui-style dual (s0, space0) test root signatures")) {
                if (imguiSimPointRS) imguiSimPointRS->Release();
                if (imguiSimLinearRS) imguiSimLinearRS->Release();
                device.Shutdown();
                return false;
            }
        }
#else
        (void)injectImGuiStyleRootSigCollision;
#endif

        struct DeviceGuard {
#ifdef _WIN32
            ID3D12RootSignature* RS0 = nullptr;
            ID3D12RootSignature* RS1 = nullptr;
#endif
            ~DeviceGuard() {
#ifdef _WIN32
                if (RS1) RS1->Release();
                if (RS0) RS0->Release();
#endif
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard{
#ifdef _WIN32
            imguiSimLinearRS, imguiSimPointRS
#endif
        };

        bool ok = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        ok &= Check(renderer.GetPhysicalAtmosphereRootSignatureDwords() <= 64u,
                    std::string(tag) + ": PhysicalAtmosphere root DWORDs > 64");

        constexpr uint32_t kW = 512u;
        constexpr uint32_t kH = 512u;
        RHI::RHITexture col8, colHDR, dep;
        auto col8Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M46Col8");
        col8Desc.Usage = col8Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M46ColHDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col8.Init(col8Desc) &&
                   colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M46Dep")),
                   std::string(tag) + ": failed creating 512x512 render targets")) {
            return false;
        }

        // 1. Render sky looking near the horizon (zero sun disk in view) in both HDR16F and Tonemapped RGBA8
        const glm::vec3 sunDir = glm::normalize(glm::vec3(0.45f, 0.55f, 0.70f));
        RenderWorld horizonWorld = MakePhysicalSkyWorld(sunDir, 0.00462512f);
        PerspectiveCamera horizonCam;
        horizonCam.SetPerspective(50.0f, 1.0f, 0.1f, 5000.0f);
        horizonCam.SetViewMatrix(
            glm::lookAt(glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, 6.18f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            glm::vec3(0.0f, 6.0f, 0.0f));

        SceneRenderSettings hdrSettings = MakeSkyOnlySettings(false);
        renderer.RenderWorldView(horizonWorld, horizonCam, &colHDR, &dep, hdrSettings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [HorizonHDR]: render failed");
        ok &= Check(ReadbackRGBA16FTexture(device, colHDR, outCap.HorizonHDR), std::string(tag) + " [HorizonHDR]: readback failed");

        SceneRenderSettings sdrSettings = MakeSkyOnlySettings(true);
        renderer.RenderWorldView(horizonWorld, horizonCam, &col8, &dep, sdrSettings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [HorizonSDR]: render failed");
        ok &= Check(ReadbackRGBA8Texture(device, col8, outCap.HorizonPixels), std::string(tag) + " [HorizonSDR]: readback failed");

        // Analyze vertical column x = kW / 2 in upper sky region (rows 8..210, safely above horizon pitch +10 deg).
        // Under the pre-fix D3D12 point-sampling + compressed-LUT bug, rows stayed locked at identical HDR texel values
        // across ~40-100px bands followed by abrupt jumps. Under the fixed shader + descriptor-set sampler, luminance
        // transitions smoothly at nearly every pixel without multi-row constant plateaus.
        if (outCap.HorizonHDR.size() == static_cast<size_t>(kW) * kH) {
            const uint32_t x = kW / 2u;
            uint32_t currentRun = 1u;
            uint32_t maxConstantRun = 1u;
            uint32_t smoothTransitions = 0u;
            float maxAdjacentStep = 0.0f;
            auto getVal = [&](uint32_t y) {
                const glm::vec4& p = outCap.HorizonHDR[static_cast<size_t>(y) * kW + x];
                return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
            };
            float prev = getVal(8u);
            const float topVal = prev;
            const float botVal = getVal(210u);
            for (uint32_t y = 9u; y <= 210u; ++y) {
                const float cur = getVal(y);
                const float diff = std::abs(cur - prev);
                maxAdjacentStep = std::max(maxAdjacentStep, diff);
                if (diff < 1e-6f) {
                    ++currentRun;
                    maxConstantRun = std::max(maxConstantRun, currentRun);
                } else {
                    ++smoothTransitions;
                    currentRun = 1u;
                }
                prev = cur;
            }
            const float totalRange = std::abs(botVal - topVal);
            ok &= Check(totalRange > 0.02f,
                        std::string(tag) + " [SmoothSkyHDR]: expected clear vertical sky luminance gradient, range=" + std::to_string(totalRange));
            ok &= Check(maxConstantRun <= 4u && smoothTransitions >= 150u,
                        std::string(tag) + " [SmoothSkyHDR]: detected point-sampled sky plateau (maxConstantRun=" +
                        std::to_string(maxConstantRun) + ", smoothTransitions=" + std::to_string(smoothTransitions) +
                        ", maxStep=" + std::to_string(maxAdjacentStep) + ")");
            ok &= Check(maxAdjacentStep < totalRange * 0.08f,
                        std::string(tag) + " [SmoothSkyHDR]: abrupt single-pixel LUT cliff detected (maxStep=" +
                        std::to_string(maxAdjacentStep) + ", totalRange=" + std::to_string(totalRange) + ")");
        }

        // 2. Solar disk angular size comparison: physical 0.00462512 rad vs oversized 0.045 rad
        // Use lowered exposure (0.12) so Mie aureole stays < 0.70 while the attenuated 18x solar disk
        // clearly separates (> 0.85) in both HDR and ACES-tonemapped SDR outputs.
        auto measureSunPixels = [&](float angularRadiusRad, std::vector<uint32_t>& outPixels, uint32_t& outBrightCount, const char* label) -> bool {
            RenderWorld sunWorld = MakePhysicalSkyWorld(sunDir, angularRadiusRad);
            sunWorld.Skybox.Exposure = 0.12f;
            PerspectiveCamera sunCam;
            sunCam.SetPerspective(45.0f, 1.0f, 0.1f, 5000.0f);
            sunCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, 6.0f, 0.0f) + sunDir, glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 6.0f, 0.0f));

            renderer.RenderWorldView(sunWorld, sunCam, &colHDR, &dep, hdrSettings, nullptr, {}, true);
            device.WaitIdle();
            if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + " HDR]: render failed")) return false;
            std::vector<glm::vec4> hdr;
            if (!Check(ReadbackRGBA16FTexture(device, colHDR, hdr), std::string(tag) + " [" + label + " HDR]: readback failed")) return false;

            outBrightCount = 0u;
            for (const auto& p : hdr) {
                if (p.r > 0.85f && p.g > 0.85f) {
                    ++outBrightCount;
                }
            }

            SceneRenderSettings sunSdrSettings = sdrSettings;
            sunSdrSettings.Exposure = 0.12f;
            renderer.RenderWorldView(sunWorld, sunCam, &col8, &dep, sunSdrSettings, nullptr, {}, true);
            device.WaitIdle();
            if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + " SDR]: render failed")) return false;
            return Check(ReadbackRGBA8Texture(device, col8, outPixels), std::string(tag) + " [" + label + " SDR]: readback failed");
        };

        uint32_t physSunPxCount = 0u;
        uint32_t legacySunPxCount = 0u;
        std::vector<uint32_t> legacySunPx;
        ok &= measureSunPixels(0.00462512f, outCap.SunPixels, physSunPxCount, "SunPhysical_0.0046");
        ok &= measureSunPixels(0.045f, legacySunPx, legacySunPxCount, "SunLarge_0.045");
        ok &= Check(physSunPxCount >= 8u && physSunPxCount <= 400u,
                    std::string(tag) + " [SunDiskSize]: physical 0.53-deg solar disk pixel count unexpected: " + std::to_string(physSunPxCount));
        ok &= Check(legacySunPxCount > physSunPxCount * 20u,
                    std::string(tag) + " [SunDiskSize]: expected physical sun disk to be far smaller than 0.045 rad (phys=" +
                    std::to_string(physSunPxCount) + ", large=" + std::to_string(legacySunPxCount) + ")");

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << " M46 Wave 0 GPU verification passed (physSunPx=" << physSunPxCount
                      << ", largeSunPx=" << legacySunPxCount << ", validationErrors=0).\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool runGPU = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") cpuOnly = true;
        else if (arg == "--gpu") runGPU = true;
    }
    if (!cpuOnly && !runGPU) {
        cpuOnly = true;
        runGPU = true;
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (cpuOnly || runGPU) {
        ok &= RunCPUChecks();
    }

    if (runGPU) {
        BackendCapture d3dCap{};
        BackendCapture vkCap{};
        // Inject D3D12 ImGui_ImplDX12-style dual (s0, space0) root signatures before renderer init!
        ok &= RunBackendGPU(RHI::RHIType::Direct3D12, d3dCap, true);
        ok &= RunBackendGPU(RHI::RHIType::Vulkan, vkCap, false);

        if (!d3dCap.HorizonPixels.empty() && d3dCap.HorizonPixels.size() == vkCap.HorizonPixels.size()) {
            const double horizonPSNR = ComputePSNRRGBA8(d3dCap.HorizonPixels, vkCap.HorizonPixels);
            const double sunPSNR = ComputePSNRRGBA8(d3dCap.SunPixels, vkCap.SunPixels);
            ok &= Check(horizonPSNR >= 45.0 && sunPSNR >= 42.0,
                        "Parity [M46]: expected D3D12 vs Vulkan sky parity >= 45/42 dB (horizon=" +
                        std::to_string(horizonPSNR) + " dB, sun=" + std::to_string(sunPSNR) + " dB)");
            if (horizonPSNR >= 45.0 && sunPSNR >= 42.0) {
                std::cout << "[PASS] D3D12 vs Vulkan M46 Parity: horizonPSNR=" << horizonPSNR
                          << " dB, sunPSNR=" << sunPSNR << " dB.\n";
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM46AtmosphereBugfixParityTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM46AtmosphereBugfixParityTests PASSED\n";
    return 0;
}
