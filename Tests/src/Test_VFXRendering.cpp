#include "ScopedAssetTestRoot.hpp"
#include "Test_VFXAcceptance.hpp"
#include "Test_AssetInspectorLifetimeGPU.hpp"
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/VFXRenderTypes.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleEffectSerializer.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <Axle/ParticleSystem.hpp>
#include <Axle/RHISceneRenderer.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderQualityPreset.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/RHIObjectPicker.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <Axle/Entity.hpp>
#include <glm/gtc/packing.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/VFXCompileQueue.hpp>
#include <Axle/MaterialCache.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/VFXEditorPanel.hpp>
#include <Axle/MaterialGraph.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstring>
#include <chrono>
#include <array>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <numeric>
#include <cmath>

namespace Axle {

    namespace {
        // Reject allocation after the real native vertex wrapper exists.
        class ScopedVertexAllocationFailure {
        public:
            explicit ScopedVertexAllocationFailure(const nri::CoreInterface& core)
                : m_Core(const_cast<nri::CoreInterface&>(core)),
                  m_Create(m_Core.CreateBuffer), m_Allocate(m_Core.AllocateMemory) {
                s_Active = this;
                m_Core.CreateBuffer = CreateBuffer;
                m_Core.AllocateMemory = AllocateMemory;
            }
            ~ScopedVertexAllocationFailure() {
                m_Core.CreateBuffer = m_Create;
                m_Core.AllocateMemory = m_Allocate;
                s_Active = nullptr;
            }
            ScopedVertexAllocationFailure(const ScopedVertexAllocationFailure&) = delete;
            ScopedVertexAllocationFailure& operator=(const ScopedVertexAllocationFailure&) = delete;
            bool WasInjected() const { return m_Injected; }
        private:
            static nri::Result NRI_CALL CreateBuffer(nri::Device& device, const nri::BufferDesc& desc, nri::Buffer*& buffer) {
                auto& self = *s_Active;
                const bool isVertex = (desc.usage & nri::BufferUsageBits::VERTEX) != 0;
                const bool isVFXParticleBuffer =
                    (desc.usage & nri::BufferUsageBits::SHADER_RESOURCE) != 0 &&
                    desc.structureStride == sizeof(VFXRenderParticle);
                self.m_Vertex = isVertex || isVFXParticleBuffer;
                return self.m_Create(device, desc, buffer);
            }
            static nri::Result NRI_CALL AllocateMemory(nri::Device& device, const nri::AllocateMemoryDesc& desc, nri::Memory*& memory) {
                auto& self = *s_Active;
                if (!self.m_Injected && self.m_Vertex) {
                    self.m_Injected = true;
                    memory = nullptr;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return self.m_Allocate(device, desc, memory);
            }
            nri::CoreInterface& m_Core;
            decltype(nri::CoreInterface::CreateBuffer) m_Create;
            decltype(nri::CoreInterface::AllocateMemory) m_Allocate;
            bool m_Injected = false;
            bool m_Vertex = false;
            static inline ScopedVertexAllocationFailure* s_Active = nullptr;
        };
    }

    bool ParseVFXBackendOption(const char* envVal, RHI::RHIType& outBackend, std::string& outError) {
        if (!envVal || envVal[0] == '\0') {
            outError = "AXLE_VFX_TEST_BACKEND environment variable not set. Please set to 'D3D12' or 'Vulkan'.";
            return false;
        }

        std::string val = envVal;
        std::transform(val.begin(), val.end(), val.begin(), [](unsigned char c) { return std::toupper(c); });

        if (val == "D3D12" || val == "DIRECT3D12" || val == "DX12") {
            outBackend = RHI::RHIType::Direct3D12;
            return true;
        } else if (val == "VULKAN" || val == "VK") {
            outBackend = RHI::RHIType::Vulkan;
            return true;
        }

        outError = "Unsupported AXLE_VFX_TEST_BACKEND value '" + std::string(envVal) + "'. Expected 'D3D12' or 'Vulkan'.";
        return false;
    }

    bool ValidateVFXCaptureDirectory(const std::string& dirPath, std::filesystem::path& outDir, std::string& outError) {
        if (dirPath.empty()) {
            outError = "Capture directory path cannot be empty.";
            return false;
        }

        try {
            outDir = std::filesystem::weakly_canonical(std::filesystem::absolute(dirPath));
            const auto assets = std::filesystem::weakly_canonical(FileSystem::GetAssetDirectory());
            const auto relative = outDir.lexically_relative(assets);
            if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..") {
                outError = "Capture output must be outside the project's asset directory.";
                return false;
            }
            if (std::filesystem::exists(outDir) && !std::filesystem::is_directory(outDir)) {
                outError = "Capture output is not a directory.";
                return false;
            }
            if (!std::filesystem::exists(outDir)) {
                std::filesystem::create_directories(outDir);
            }
            return true;
        } catch (const std::exception& e) {
            outError = "Failed to create or access capture directory: " + std::string(e.what());
            return false;
        }
    }

    VFXReadbackLayout GetVFXReadbackLayout(uint32_t width, uint32_t height, bool hdr) {
        VFXReadbackLayout layout;
        if (!width || !height)
            return layout;
        layout.BytesPerPixel = hdr ? 8 : 4; // 8 bytes for RGBA16F, 4 bytes for RGBA8
        const uint64_t rawRowPitch = static_cast<uint64_t>(width) * layout.BytesPerPixel;
        if (rawRowPitch > 0xffffff00ull)
            return {};
        // Align to 256 bytes per D3D12 texture pitch alignment requirement
        layout.RowPitch = static_cast<uint32_t>((rawRowPitch + 255) & ~255ull);
        layout.SlicePitch = static_cast<uint64_t>(layout.RowPitch) * height;
        return layout;
    }

    std::string FormatVFXTimingReport(const std::string& deviceName, const std::string& backend,
                                     uint32_t width, uint32_t height, uint8_t sampleCount,
                                     const std::vector<double>& frameTimesMs) {
        if (frameTimesMs.empty()) return "No timing samples recorded.";

        double minTime = *std::min_element(frameTimesMs.begin(), frameTimesMs.end());
        double maxTime = *std::max_element(frameTimesMs.begin(), frameTimesMs.end());
        double sum = std::accumulate(frameTimesMs.begin(), frameTimesMs.end(), 0.0);
        double avgTime = sum / frameTimesMs.size();

        std::string report = "=== VFX RHI Rendering Performance Report ===\n";
        report += "Device: " + deviceName + " (" + backend + ")\n";
        report += "Resolution: " + std::to_string(width) + "x" + std::to_string(height) + ", Samples: " + std::to_string(sampleCount) + "\n";
        report += "Frame Count: " + std::to_string(frameTimesMs.size()) + "\n";
        report += "Average Time: " + std::to_string(avgTime) + " ms\n";
        report += "Min Time: " + std::to_string(minTime) + " ms\n";
        report += "Max Time: " + std::to_string(maxTime) + " ms\n";
        return report;
    }

    bool VerifyVFXRendering(const std::filesystem::path& root) {
        using namespace Axle::RHI;

        const char* backendEnv = std::getenv("AXLE_VFX_TEST_BACKEND");
        RHIType targetBackend = RHIType::Direct3D12;
        std::string error;
        if (!ParseVFXBackendOption(backendEnv, targetBackend, error)) {
            std::cout << "  [VFX GPU ACCEPTANCE] " << error << "\n";
            std::cout << "  [VFX GPU ACCEPTANCE] GPU tests were not requested.\n";
            return false;
        }

        auto& device = RHIDevice::Get();
        if (!device.IsInitialized()) {
            RHIDeviceDesc desc;
            desc.PreferredBackend = targetBackend;
            desc.AllowFallback = false;
            desc.Headless = true;
            desc.EnableNRIValidation = true;
            desc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(targetBackend);
            std::cout << "  [VFX GPU ACCEPTANCE] Graphics API validation: "
                      << (desc.EnableValidation ? "ENABLED" : "NOT RUN (layer unavailable)") << "\n";
            if (!device.Init(desc)) {
                std::cout << "  [VFX GPU ACCEPTANCE] Failed to initialize the explicitly requested hardware "
                             "backend.\n";
                std::cout << "  [VFX GPU ACCEPTANCE] Physical GPU execution status: NOT RUN.\n";
                return false;
            }
        }

        if (device.GetBackend() != targetBackend) {
            std::cout << "  [VFX GPU ACCEPTANCE] Active backend mismatch; expected "
                      << (targetBackend == RHIType::Direct3D12 ? "Direct3D 12" : "Vulkan") << "\n";
            return false;
        }

        std::cout << "  [VFX GPU ACCEPTANCE] Hardware device active: " << RHITypeToString(device.GetBackend()) << "\n";
        auto check = [](bool ok, const char *message) {
            std::cout << "  [VFX GPU] " << (ok ? "PASS: " : "FAIL: ") << message << std::endl;
            return ok;
        };
        if (!check(!device.GetCapabilities().IsSoftwareAdapter,
                   "Physical hardware; software adapters are rejected"))
            return false;
        {
            RHIBuffer failedBuffer;
            bool failedCleanly = false;
            {
                ScopedVertexAllocationFailure failure(device.GetNRICore());
                failedCleanly = !failedBuffer.Init(RHIBufferDesc::Vertex(1024, RHIMemoryLocation::HostUpload)) &&
                    failure.WasInjected() && !failedBuffer.IsValid() && failedBuffer.GetNative() == nullptr &&
                    failedBuffer.GetSize() == 0;
            }
            if (!check(failedCleanly, "Failed vertex allocation does not publish an unbound NRI buffer"))
                return false;
            if (!check(failedBuffer.Init(RHIBufferDesc::Vertex(1024, RHIMemoryLocation::HostUpload)),
                       "Buffer can recover after a failed allocation"))
                return false;
        }
        std::filesystem::path captures;
        const char *captureEnv = std::getenv("AXLE_VFX_CAPTURE_DIR");
        const auto output = captureEnv ? std::filesystem::path(captureEnv)
                                       : root / "build" / "vfx-captures" /
                                             (targetBackend == RHIType::Vulkan ? "vulkan" : "d3d12");
        if (!ValidateVFXCaptureDirectory(output.string(), captures, error)) {
            std::cerr << error << std::endl;
            return false;
        }
        Axle::Tests::ScopedAssetTestRoot ownedAssets(captures);
        auto writeTexture = [&](const char *name, std::array<uint8_t, 4> rgba) {
            auto path = captures / name;
            std::ofstream file(path, std::ios::binary);
            uint8_t header[18]{};
            header[2] = 2;
            header[12] = 2;
            header[14] = 2;
            header[16] = 32;
            header[17] = 0x28;
            file.write(reinterpret_cast<char *>(header), 18);
            uint8_t bgra[] = {rgba[2], rgba[1], rgba[0], rgba[3]};
            for (int i = 0; i < 4; ++i)
                file.write(reinterpret_cast<char *>(bgra), 4);
            return path.string();
        };
        auto red = writeTexture("red.tga", {255, 0, 0, 255});
        auto green = writeTexture("green.tga", {0, 255, 0, 255});
        auto translucent = writeTexture("translucent.tga", {255, 0, 0, 64});
        if (targetBackend == RHIType::Direct3D12) {
            ImGuiLayer ui(ImGuiBackendType::Direct3D12);
            ui.Init(nullptr);
            if (!VerifyAssetInspectorTextureLifetimeD3D12(red, green, &ui)) return false;
            // Exercise the production authoring panel and its own scene/viewport, not a duplicate renderer.
            ImGui::GetIO().IniFilename = nullptr;
            ImGui::GetIO().DisplaySize = ImVec2(1280, 780);
            VFXEditorPanel panel;
            panel.SetOpen(true);
            panel.InitRHI(&ui);
            panel.FramePreview();
            auto readTexture = [&](RHITexture& texture) {
                const auto w = texture.GetWidth(), h = texture.GetHeight();
                const auto layout = GetVFXReadbackLayout(w, h, false);
                RHIBuffer buffer;
                RHIBufferDesc desc;
                desc.Size = layout.SlicePitch;
                desc.MemoryLocation = RHIMemoryLocation::HostReadback;
                RHICommandBuffer command;
                if (!buffer.Init(desc) || !command.Init() || !command.Begin()) return std::vector<uint8_t>{};
                command.TransitionTexture(texture.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                nri::TextureDataLayoutDesc data{};
                data.rowPitch = layout.RowPitch; data.slicePitch = layout.SlicePitch;
                nri::TextureRegionDesc region{};
                region.width = w; region.height = h; region.depth = 1;
                command.ReadbackTextureToBuffer(*buffer.GetNative(), data, *texture.GetNative(), region);
                command.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                if (!command.End() || !command.Submit()) return std::vector<uint8_t>{};
                device.WaitIdle();
                auto* mapped = static_cast<const uint8_t*>(buffer.Map());
                if (!mapped) return std::vector<uint8_t>{};
                std::vector<uint8_t> pixels(w * h * 4);
                for (uint32_t y = 0; y < h; ++y) std::memcpy(pixels.data() + y * w * 4, mapped + y * layout.RowPitch, w * 4);
                buffer.Unmap();
                return pixels;
            };
            std::array<size_t, 3> previewRed{};
            for (int frame = 0; frame < 3; ++frame) {
                if (frame == 1) {
                    panel.AddEmitterStack("Authored Emitter");
                    auto config = ParticleEmitterConfig::CreateNeutral();
                    config.EmissionRate = 0; config.InitialSpeed = {0, 0}; config.StartSize = {2, 2};
                    config.StartColor = {1, 0, 0, 1};
                    panel.SetEmitterConfig(config);
                    panel.TriggerBurst(1);
                } else if (frame == 2) panel.RemoveEmitterStack(0);
                ui.Begin();
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(ImVec2(1280, 780));
                panel.OnImGuiRender();
                ImGui::Render();
                RHITexture canvas;
                RHICommandBuffer command;
                if (!canvas.Init(RHITextureDesc::RenderTarget2D(1280, 780)) || !command.Init() || !command.Begin()) return false;
                command.TransitionTexture(canvas.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc attachment{};
                attachment.descriptor = canvas.GetRTV(); attachment.loadOp = nri::LoadOp::CLEAR; attachment.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc rendering{};
                rendering.colors = &attachment; rendering.colorNum = 1;
                command.BeginRendering(rendering);
                ui.Render(&command);
                command.EndRendering();
                command.TransitionTexture(canvas.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
                if (!command.End() || !command.Submit()) return false;
                device.WaitIdle();
                auto* viewport = panel.GetRHIViewport();
                if (!check(viewport && viewport->IsValid(), "Authoring panel creates a valid production RHI viewport")) return false;
                const auto pixels = readTexture(*viewport->GetColorTexture());
                const auto w = viewport->GetColorTexture()->GetWidth(), h = viewport->GetColorTexture()->GetHeight();
                if (!check(!pixels.empty(), "Authoring panel preview readback")) return false;
                // Grid geometry can cover the exact center; measure a visible region instead.
                for (size_t pixel = 0; pixel < pixels.size(); pixel += 4)
                    if (pixels[pixel] > 180 && pixels[pixel + 1] < 80 && pixels[pixel + 2] < 80) ++previewRed[frame];
                if (frame == 1) {
                    const auto image = readTexture(canvas);
                    if (!check(!image.empty(), "Full editor workspace renders through real ImGui D3D12 backend")) return false;
                    std::ofstream output(captures / "vfx-editor-workspace.ppm", std::ios::binary);
                    output << "P6\n1280 780\n255\n";
                    for (size_t pixel = 0; pixel < image.size(); pixel += 4) output.write(reinterpret_cast<const char*>(image.data() + pixel), 3);
                    if (!check(bool(output), "Authoring workspace capture written")) return false;
                }
                ui.End();
            }
            if (!check(previewRed[1] > previewRed[0] + 500 && previewRed[1] > previewRed[2] + 500,
                       "Authoring empty -> neutral emitter -> empty changes real preview pixels without phantom emitters")) return false;

        }
        RHISceneRenderer renderer;
        if (!check(renderer.Init(device, false), "Production scene/particle renderer initialization"))
            return false;
        constexpr uint32_t resolution = 128;
        RHITexture color, depth;
        if (!check(color.Init(RHITextureDesc::RenderTarget2D(resolution, resolution)) &&
                       depth.Init(RHITextureDesc::DepthStencil2D(resolution, resolution)),
                   "Offscreen render targets"))
            return false;
        const auto layout = GetVFXReadbackLayout(resolution, resolution, false);
        RHIBuffer readback;
        RHIBufferDesc readDesc;
        readDesc.Size = layout.SlicePitch * 2;
        readDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHICommandBuffer copy;
        if (!check(readback.Init(readDesc) && copy.Init(), "Host readback resources"))
            return false;
        PerspectiveCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
        camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 4), glm::vec3(0), glm::vec3(0, 1, 0)),
                             glm::vec3(0, 0, 4));
        auto scene = std::make_shared<Scene>();
        scene->CreateEntity("Authored VFX fixture light").AddComponent<DirectionalLightComponent>().CastShadows=false;
        auto entity = scene->CreateEntity("Particle readback fixture");
        auto &effect = entity.AddComponent<VFXComponent>();
        ParticleEffectDefinition fixtureDef;
        fixtureDef.SchemaVersion = 3;
        fixtureDef.Name = "ReadbackFixture";
        ParticleEmitterConfig cfg;
        cfg.EmissionRate = 0;
        cfg.LightingEnabled = false;
        cfg.SoftnessDistance = 0;
        cfg.SimulationSpace = ParticleSimulationSpace::World;
        for (int i = 0; i < 2; ++i) {
            EmitterDefinition ed;
            ed.Id = i ? "right" : "left";
            ed.Name = i ? "Right" : "Left";
            ed.Config = cfg;
            ed.Resources.TexturePath = i ? green : red;
            ed.Resources.UseTexture = true;
            fixtureDef.Emitters.push_back(std::move(ed));
        }
        effect.SetInlineDefinition(fixtureDef);
        const auto vfxHandle = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
        auto *vfxInst = scene->GetVFXSystem().GetInstance(vfxHandle);
        for (int i = 0; i < 2; ++i) {
            ParticleSpawnData particle;
            particle.Position = {i ? 0.8f : -0.8f, 0, 0};
            particle.StartSize = particle.EndSize = 0.9f;
            particle.StartColor = glm::vec4(1);
            vfxInst->Emitters[i].System->GetPool().Spawn(particle);
        }
        SceneRenderSettings settings;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableStudioLightLobes = false;
        settings.ClearColor = glm::vec4(0, 0, 0, 1);
        std::vector<double> timings;
        auto *renderTarget = &color;
        auto *renderDepth = &depth;
        auto render = [&]() {
            auto start = std::chrono::steady_clock::now();
            renderer.RenderScene(scene, camera, renderTarget, renderDepth, settings);
            timings.push_back(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            const auto w = renderTarget->GetWidth(), h = renderTarget->GetHeight();
            const auto imageLayout =
                GetVFXReadbackLayout(w, h, renderTarget->GetFormat() == RHITextureFormat::RGBA16_FLOAT);
            if (imageLayout.SlicePitch > readback.GetSize())
                return std::vector<uint8_t>{};
            if (!copy.Reset() || !copy.Begin())
                return std::vector<uint8_t>{};
            copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::ShaderResource,
                                   RHIResourceLayout::CopySource);
            nri::TextureDataLayoutDesc textureLayout{};
            textureLayout.rowPitch = imageLayout.RowPitch;
            textureLayout.slicePitch = imageLayout.SlicePitch;
            nri::TextureRegionDesc region{};
            region.width = w;
            region.height = h;
            region.depth = 1;
            copy.ReadbackTextureToBuffer(*readback.GetNative(),
                                                           textureLayout, *renderTarget->GetNative(), region);
            copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::CopySource,
                                   RHIResourceLayout::ShaderResource);
            if (!copy.End() || !copy.Submit())
                return std::vector<uint8_t>{};
            device.WaitIdle();
            auto *mapped = static_cast<const uint8_t *>(readback.Map());
            if (!mapped)
                return std::vector<uint8_t>{};
            std::vector<uint8_t> pixels(w * h * imageLayout.BytesPerPixel);
            for (uint32_t y = 0; y < h; ++y)
                std::memcpy(pixels.data() + y * w * imageLayout.BytesPerPixel,
                            mapped + y * imageLayout.RowPitch, w * imageLayout.BytesPerPixel);
            readback.Unmap();
            return pixels;
        };
        auto sum = [](const auto &pixels, uint32_t minX, uint32_t maxX, uint32_t channel) {
            uint64_t value = 0;
            if (pixels.size() != resolution * resolution * 4)
                return value;
            for (uint32_t y = 0; y < resolution; ++y)
                for (uint32_t x = minX; x < maxX; ++x)
                    value += pixels[(y * resolution + x) * 4 + channel];
            return value;
        };
        auto capture = [&](const std::string &name, const std::vector<uint8_t> &pixels) {
            if (pixels.size() != resolution * resolution * 4)
                return false;
            std::ofstream file(captures / (name + ".tga"), std::ios::binary);
            uint8_t header[18]{};
            header[2] = 2;
            header[12] = resolution;
            header[14] = resolution;
            header[16] = 32;
            header[17] = 0x28;
            file.write(reinterpret_cast<char *>(header), 18);
            for (size_t i = 0; i < pixels.size(); i += 4) {
                uint8_t bgra[] = {pixels[i + 2], pixels[i + 1], pixels[i], pixels[i + 3]};
                file.write(reinterpret_cast<char *>(bgra), 4);
            }
            return file.good();
        };
        auto first = render();
        if (!check(sum(first, 0, 64, 0) > sum(first, 0, 64, 1) * 2 + 1000 &&
                       sum(first, 64, 128, 1) > sum(first, 64, 128, 0) * 2 + 1000,
                   "Distinct textures survive two GPU draws"))
            return false;
        if (!capture("descriptor-isolation", first))
            return false;
        std::reverse(vfxInst->Emitters.begin(), vfxInst->Emitters.end());
        if (!check(render() == first,
                   "Reversed disjoint submission preserves descriptors and instance buffers"))
            return false;
        std::reverse(vfxInst->Emitters.begin(), vfxInst->Emitters.end());
        {
            auto& growingPool = vfxInst->Emitters[0].System->GetPool();
            ParticleSpawnData particle;
            particle.Position = {-0.8f, 0, 0};
            particle.StartSize = particle.EndSize = 0.9f;
            particle.StartColor = glm::vec4(1);
            while (growingPool.GetActiveCount() < 300) {
                if (growingPool.Spawn(particle) == ParticlePool::INVALID_INDEX) return false;
            }
            std::vector<uint8_t> skipped;
            bool injected = false;
            {
                ScopedVertexAllocationFailure failure(device.GetNRICore());
                skipped = render();
                injected = failure.WasInjected();
            }
            if (!check(injected && sum(skipped, 0, 64, 0) == 0 && sum(skipped, 64, 128, 1) > 1000,
                       "Failed particle growth skips only that draw and preserves other emitters"))
                return false;
            auto recovered = render();
            if (!check(sum(recovered, 0, 64, 0) > 1000 && sum(recovered, 64, 128, 1) > 1000,
                       "Particle vertex buffer recovers on the next frame after allocation failure"))
                return false;
            growingPool.Reset();
            growingPool.Spawn(particle);
        }
        auto &left = vfxInst->Emitters[0];
        left.Resources.UseTexture = false;
        auto disabled = render();
        if (!check(sum(disabled, 0, 64, 1) > 1000,
                   "Disabled texture uses untextured fallback without losing assignment"))
            return false;
        left.Resources.UseTexture = true;
        left.Resources.TexturePath = green;
        auto replaced = render();
        if (!check(sum(replaced, 0, 64, 1) > sum(replaced, 0, 64, 0) * 2 + 1000,
                   "Texture replacement reaches shader"))
            return false;
        left.Resources.TexturePath = "missing-vfx-fixture.png";
        auto missing = render();
        if (!check(sum(missing, 0, 64, 1) > 1000, "Missing texture has a visible fallback"))
            return false;
        left.Resources.TexturePath = red;
        Material material("Particle cutout");
        material.SetSurfaceType(SurfaceType::Cutout);
        material.SetAlphaCutoff(0.5f);
        auto materialPath = (captures / "cutout.axleasset").string();
        if (!material.Save(materialPath))
            return false;
        left.Resources.MaterialPath = materialPath;
        left.Resources.TexturePath = translucent;
        auto cutout = render();
        if (!check(sum(cutout, 0, 64, 0) == 0, "Assigned material alpha cutoff actually discards fragments"))
            return false;
        auto loadedMaterial = MaterialCache::GetMaterial(materialPath);
        if (!loadedMaterial)
            return false;
        loadedMaterial->SetAlphaCutoff(0.1f);
        auto visible = render();
        if (!check(sum(visible, 0, 64, 0) > 1000, "Changed material cutoff reaches the real particle shader"))
            return false;
        loadedMaterial->SetEmissionColor({0, 0, 1});
        loadedMaterial->SetEmissionIntensity(0.5f);
        auto emissive = render();
        if (!check(sum(emissive, 0, 64, 2) > sum(visible, 0, 64, 2) + 1000,
                   "Material emission reaches GPU particles"))
            return false;
        loadedMaterial->SetEmissionIntensity(0);
        loadedMaterial->SetAlbedoColor({0.2f, 1, 1, 1});
        if (!check(sum(render(), 0, 64, 0) + 1000 < sum(visible, 0, 64, 0),
                   "Material base tint reaches GPU particles"))
            return false;
        loadedMaterial->SetAlbedoColor(glm::vec4(1));
        auto split = writeTexture("split.tga", {255, 0, 0, 255});
        {
            std::fstream image(split, std::ios::in | std::ios::out | std::ios::binary);
            image.seekp(18);
            for (int y = 0; y < 2; ++y) {
                uint8_t row[] = {0, 0, 255, 255, 255, 0, 0, 255};
                image.write(reinterpret_cast<char *>(row), 8);
            }
        }
        left.Resources.TexturePath = split;
        loadedMaterial->SetUVScale({0.25f, 1});
        loadedMaterial->SetUVOffset({0, 0});
        auto uvLeft = render();
        loadedMaterial->SetUVOffset({0.75f, 0});
        auto uvRight = render();
        if (!check(sum(uvLeft, 0, 64, 0) > sum(uvLeft, 0, 64, 2) * 2 + 1000 &&
                       sum(uvRight, 0, 64, 2) > sum(uvRight, 0, 64, 0) * 2 + 1000,
                   "Material UV transform changes sampled texels"))
            return false;
        left.Resources.MaterialPath.clear();
        left.Resources.TexturePath = red;
        settings.ClearColor = glm::vec4(0.4f, 0.4f, 0.4f, 1);
        auto alphaOnGray = render();
        left.Config.BlendMode = ParticleBlendMode::Multiply;
        auto multiplied = render();
        if (!check(sum(multiplied, 0, 64, 0) + 1000 < sum(alphaOnGray, 0, 64, 0) &&
                       sum(multiplied, 0, 64, 0) > sum(multiplied, 0, 64, 1) + 1000,
                   "Multiply blending modulates the destination"))
            return false;
        left.Config.BlendMode = ParticleBlendMode::PremultipliedAlpha;
        auto premul = render();
        if (!check(sum(premul, 0, 64, 0) > 1000, "PremultipliedAlpha particle renders cleanly"))
            return false;
        left.Config.BlendMode = ParticleBlendMode::AlphaBlend;
        left.Config.SortLayer = -1;
        auto preTransparent = render();
        if (!check(sum(preTransparent, 0, 64, 0) > 1000, "PreTransparent SortLayer < 0 renders cleanly"))
            return false;
        left.Config.SortLayer = 0;
        settings.ClearColor = {0, 0, 0, 1};
        left.Config.NearFadeEnabled = true;
        left.Config.NearFadeStart = 10;
        left.Config.NearFadeEnd = 20;
        if (!check(sum(render(), 0, 64, 0) == 0, "Near camera fading reaches shader"))
            return false;
        left.Config.NearFadeEnabled = false;
        left.Config.FarFadeEnabled = true;
        left.Config.FarFadeStart = 1;
        left.Config.FarFadeEnd = 2;
        if (!check(sum(render(), 0, 64, 0) == 0, "Far camera fading reaches shader"))
            return false;
        left.Config.FarFadeEnabled = false;
        // Normal maps and lighting are changed on already-spawned particles, including paused previews.
        left.Config.LightingEnabled = true;
        auto lit = render();
        left.Resources.NormalMapPath = writeTexture("normal.tga", {0, 128, 128, 255});
        left.Resources.UseNormalMap = true;
        auto normalMapped = render();
        if (!check(normalMapped != lit, "Normal texture and live lighting flags change GPU pixels"))
            return false;
        left.Resources.NormalMapPath.clear();
        left.Resources.UseNormalMap = false;
        left.Config.LightingEnabled = false;
        auto occluder = scene->CreateEntity("Opaque depth fixture");
        occluder.AddComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
        auto &transform = occluder.GetComponent<TransformComponent>();
        transform.Translation = {-0.8f, 0, -0.4f};
        transform.Scale = {0.45f, 0.45f, 0.05f};
        auto &opaqueMaterial = occluder.AddComponent<MaterialComponent>();
        opaqueMaterial.AlbedoColor = {0, 0, 0, 1};
        opaqueMaterial.EnableSpecularHighlights = false;
        opaqueMaterial.EnableEnvironmentReflections = false;
        left.Config.SoftnessDistance = 0;
        auto hardIntersection = render();
        left.Config.SoftnessDistance = 1;
        auto softIntersection = render();
        if (!check(sum(softIntersection, 0, 64, 0) + 1000 < sum(hardIntersection, 0, 64, 0),
                   "Soft intersections sample actual opaque geometry depth"))
            return false;
        if (!capture("soft-depth", softIntersection))
            return false;
        scene->DestroyEntity(occluder);
        left.Config.SoftnessDistance = 0;
        // Explicit MSAA and HDR fallback paths must remain drawable.
        settings.MSAASamples = 4;
        if (!check(sum(render(), 0, 64, 0) > 1000, "MSAA particle pipeline and resolve"))
            return false;
        settings.MSAASamples = 1;
        settings.EnableToneMapping = true;
        if (!check(sum(render(), 0, 64, 0) > 1000, "HDR particle target and tone mapping"))
            return false;
        settings.EnableToneMapping = false;
        RHITexture oddColor, oddDepth, hdrColor;
        if (!oddColor.Init(RHITextureDesc::RenderTarget2D(65, 33)) ||
            !oddDepth.Init(RHITextureDesc::DepthStencil2D(65, 33)))
            return false;
        renderTarget = &oddColor;
        renderDepth = &oddDepth;
        auto odd = render();
        if (!check(odd.size() == 65 * 33 * 4 && std::any_of(odd.begin(), odd.end(),
                                                            [index = size_t{0}](uint8_t byte) mutable {
                                                                return index++ % 4 != 3 && byte != 0;
                                                            }),
                   "Odd-sized resize uses aligned readback rows"))
            return false;
        if (!hdrColor.Init(
                RHITextureDesc::RenderTarget2D(resolution, resolution, RHITextureFormat::RGBA16_FLOAT)))
            return false;
        renderTarget = &hdrColor;
        renderDepth = &depth;
        auto hdr = render();
        bool finite = hdr.size() == resolution * resolution * 8;
        uint64_t hdrEnergy = 0;
        for (size_t i = 0; i + 1 < hdr.size(); i += 2) {
            uint16_t half = static_cast<uint16_t>(hdr[i] | (hdr[i + 1] << 8));
            if ((half & 0x7c00) == 0x7c00)
                finite = false;
            if (i % 8 < 6)
                hdrEnergy += half;
        }
        if (!check(finite && hdrEnergy > 1000, "RGBA16F readback contains finite rendered HDR pixels"))
            return false;
        renderTarget = &color;
        renderDepth = &depth;
        // Each authored reference is loaded, simulated, saved and reopened through production adapters.
        for (const char *name : {"Campfire_v2", "CollisionSparks", "VehicleBackfire"}) {
            auto source = root / "Tests" / "Fixtures" / "Assets" / "VFX" / (std::string(name) + ".axleasset");
            ParticleEffectDefinition loadedDef;
            if (!VFXAssetCodec::LoadFromFile(source.string(), loadedDef))
                return false;
            effect.SetInlineDefinition(loadedDef);
            const auto h1 = scene->GetVFXSystem().RebuildInstance(*scene, static_cast<entt::entity>(entity));
            for (int tick = 0; tick < 30; ++tick)
                scene->GetVFXSystem().UpdateSingleInstance(h1, 1.0f / 60.0f);
            auto before = render();
            if (!check(sum(before, 0, 128, 0) + sum(before, 0, 128, 1) + sum(before, 0, 128, 2) > 100,
                       "Authored reference renders visible particles"))
                return false;
            auto saved = (captures / (std::string(name) + ".axleasset")).string();
            ParticleEffectDefinition reopenedDef;
            if (!VFXAssetCodec::SaveToFile(saved, loadedDef) || !VFXAssetCodec::LoadFromFile(saved, reopenedDef))
                return false;
            effect.SetInlineDefinition(reopenedDef);
            const auto h2 = scene->GetVFXSystem().RebuildInstance(*scene, static_cast<entt::entity>(entity));
            for (int tick = 0; tick < 30; ++tick)
                scene->GetVFXSystem().UpdateSingleInstance(h2, 1.0f / 60.0f);
            if (!check(render() == before,
                       "Reference save/reopen reproduces GPU output at the same seeded tick"))
                return false;
            if (!capture(name, before))
                return false;
        }
        // New emitters grow every frame; existing tests mostly reused fixed particle counts.
        auto growing = CreateDefaultParticleEffect("New VFX growth regression");
        growing.Emitters[0].Config.EmissionRate = 50;
        growing.Emitters[0].Config.Lifetime = FloatRange(1, 2);
        growing.Emitters[0].Config.InitialSpeed = FloatRange(0, 0);
        growing.Emitters[0].Config.Shape.Radius = 0;
        growing.Emitters[0].Config.StartSize = FloatRange(0.2f, 0.2f);
        effect.SetInlineDefinition(growing);
        const auto growHandle = scene->GetVFXSystem().RebuildInstance(*scene, static_cast<entt::entity>(entity));
        for (int tick = 0; tick < 180; ++tick) {
            scene->GetVFXSystem().UpdateSingleInstance(growHandle, 1.0f / 60.0f);
            auto pixels = render();
            if (pixels.size() != resolution * resolution * 4)
                return false;
        }
        if (!check(renderer.GetDrawCallCount() > 0, "New VFX survives continuous particle buffer growth"))
            return false;

        // =========================================================================
        // M20-B2.2: Unified VFX x M16 MaterialGraph Particle* Stage Nodes
        // =========================================================================
        {
            auto mgScene = std::make_shared<Scene>();
            auto sunEnt = mgScene->CreateEntity("MG Sun");
            auto& dirLight = sunEnt.AddComponent<DirectionalLightComponent>();
            dirLight.CastShadows = false;
            dirLight.Intensity = 1.0f;
            dirLight.AmbientIntensity = 0.25f;

            auto mgEnt = mgScene->CreateEntity("MG Particle Entity");
            auto& mgComp = mgEnt.AddComponent<VFXComponent>();

            auto writeWhiteTex = writeTexture("mg_white.tga", {255, 255, 255, 255});
            auto addPinF = [](std::string n, float v) -> MaterialGraphPin {
                return {std::move(n), MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {v}}, {}};
            };
            auto addPinV2 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
                return {std::move(n), MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, std::move(v)}, {}};
            };
            auto addPinV3 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
                return {std::move(n), MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, std::move(v)}, {}};
            };
            auto promoteOutput = [](MaterialGraphDocument& doc) {
                const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                doc.Nodes[0].Inputs.clear();
                for (const auto& pin : masterDef->Signatures.back().Inputs) {
                    doc.Nodes[0].Inputs.push_back({pin.Name, *pin.Type, pin.Default, {}});
                }
            };
            auto makeNode = [](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                               std::vector<MaterialGraphPin> outputs, std::vector<MaterialNodeProperty> props = {}) {
                MaterialGraphNode n;
                n.ID = id; n.Type = std::move(type);
                n.Inputs = std::move(inputs); n.Outputs = std::move(outputs);
                n.Properties = std::move(props);
                return n;
            };

            // 1. Parity graph: BaseColor = SampleTexture2D(mg_white, FlipbookUV.uv0).rgb * ParticleColor.rgb,
            //    Opacity = SampleTexture2D.a * ParticleColor.a (exact match to VFXParticleUber Flat path!)
            const auto parityGraphPath = captures / "mg_vfx_parity.axleasset";
            {
                auto doc = MaterialGraph::Create("MG_VFX_Parity");
                doc.Identity = 81000011ULL;
                doc.SurfaceType = "Transparent";
                doc.CullMode = "None";
                doc.DepthWrite = false;
                promoteOutput(doc);

                doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                    {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"a", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(3, "FlipbookUV", {},
                    {{"uv0", MaterialValueType::Float2, {}, {}}, {"uv1", MaterialValueType::Float2, {}, {}}, {"blend", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(4, "SampleTexture2D", {addPinV2("uv", {0, 0})},
                    {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"a", MaterialValueType::Float, {}, {}}},
                    {{"texturePath", std::string("mg_white.tga"), {}},
                     {"colorSpace", std::string("sRGB"), {}},
                     {"sampler", std::string("LinearClamp"), {}},
                     {"fallback", std::string("White"), {}}}));
                doc.Nodes.push_back(makeNode(5, "Multiply",
                    {addPinV3("a", {1, 1, 1}), addPinV3("b", {1, 1, 1})},
                    {{"result", MaterialValueType::Float3, {}, {}}}));
                doc.Nodes.push_back(makeNode(6, "Multiply",
                    {addPinF("a", 1.0f), addPinF("b", 1.0f)},
                    {{"result", MaterialValueType::Float, {}, {}}}));
                doc.Connections = {
                    {{3, "uv0"}, {4, "uv"}, {}},
                    {{4, "rgb"}, {5, "a"}, {}},
                    {{2, "rgb"}, {5, "b"}, {}},
                    {{5, "result"}, {1, "BaseColor"}, {}},
                    {{4, "a"}, {6, "a"}, {}},
                    {{2, "a"}, {6, "b"}, {}},
                    {{6, "result"}, {1, "Opacity"}, {}}
                };
                if (!check(MaterialGraph::Save(parityGraphPath, doc), "Save MG_VFX_Parity graph")) return false;
            }

            ParticleEffectDefinition mgDef;
            mgDef.SchemaVersion = 3;
            mgDef.Name = "MGParityFixture";
            EmitterDefinition em;
            em.Id = "mg";
            em.Name = "MG";
            em.Config.EmissionRate = 0;
            em.Config.LightingEnabled = false;
            em.Config.SoftnessDistance = 0.0f;
            em.Config.NearFadeEnabled = false;
            em.Config.FarFadeEnabled = false;
            em.Config.SimulationSpace = ParticleSimulationSpace::World;
            em.Config.ShadingModel = ParticleShadingModel::Unlit;
            em.Resources.UseTexture = true;
            em.Resources.TexturePath = writeWhiteTex;
            mgDef.Emitters.push_back(em);
            mgComp.SetInlineDefinition(mgDef);

            const auto mgHandle = mgScene->GetVFXSystem().EnsureInstance(*mgScene, static_cast<entt::entity>(mgEnt));
            auto* mgInst = mgScene->GetVFXSystem().GetInstance(mgHandle);
            if (!check(mgInst && !mgInst->Emitters.empty(), "Instantiate MG parity fixture")) return false;

            auto spawnOne = [&](const glm::vec4& col, const glm::vec3& vel = {0, 0, 0},
                                const glm::vec4& customData = {0, 0, 0, 0}, uint32_t uid = 1,
                                float lifetime = 2.0f) {
                auto& pool = mgInst->Emitters[0].System->GetPool();
                pool.Reset();
                ParticleSpawnData sp;
                sp.Position = {0.0f, 0.0f, 0.0f};
                sp.Velocity = vel;
                sp.StartSize = sp.EndSize = 1.6f;
                sp.StartColor = sp.EndColor = col;
                sp.Lifetime = lifetime;
                sp.CustomData = customData;
                sp.ParticleUID = uid;
                pool.Spawn(sp);
            };
            auto renderMG = [&]() {
                renderer.RenderScene(mgScene, camera, renderTarget, renderDepth, settings);
                const auto w = renderTarget->GetWidth(), h = renderTarget->GetHeight();
                const auto imageLayout = GetVFXReadbackLayout(w, h, false);
                if (!copy.Reset() || !copy.Begin()) return std::vector<uint8_t>{};
                copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                nri::TextureDataLayoutDesc tl{}; tl.rowPitch = imageLayout.RowPitch; tl.slicePitch = imageLayout.SlicePitch;
                nri::TextureRegionDesc rg{}; rg.width = w; rg.height = h; rg.depth = 1;
                copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *renderTarget->GetNative(), rg);
                copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                if (!copy.End() || !copy.Submit()) return std::vector<uint8_t>{};
                device.WaitIdle();
                auto* mapped = static_cast<const uint8_t*>(readback.Map());
                if (!mapped) return std::vector<uint8_t>{};
                std::vector<uint8_t> px(w * h * 4);
                for (uint32_t y = 0; y < h; ++y) std::memcpy(px.data() + y * w * 4, mapped + y * imageLayout.RowPitch, w * 4);
                readback.Unmap();
                return px;
            };
            auto maxDiff = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) -> int {
                if (a.size() != b.size()) return 255;
                int d = 0;
                for (size_t i = 0; i < a.size(); ++i) d = std::max(d, std::abs(int(a[i]) - int(b[i])));
                return d;
            };

            settings.ClearColor = {0, 0, 0, 1};
            spawnOne({0.8f, 0.25f, 0.1f, 0.9f});
            mgInst->Emitters[0].Resources.MaterialPath.clear();
            const auto flatUnlit = renderMG();
            mgInst->Emitters[0].Resources.MaterialPath = parityGraphPath.string();
            const auto graphUnlit = renderMG();
            if (!check(sum(graphUnlit, 0, resolution, 0) > 1000 && maxDiff(flatUnlit, graphUnlit) <= 2,
                       "Unlit Flat vs MaterialGraph particle pixel parity within <= 2/255"))
                return false;

            // VolumetricWrap Flat vs MaterialGraph parity
            mgInst->Emitters[0].Config.LightingEnabled = true;
            mgInst->Emitters[0].Config.ShadingModel = ParticleShadingModel::VolumetricWrap;
            mgInst->Emitters[0].Resources.MaterialPath.clear();
            const auto flatWrap = renderMG();
            mgInst->Emitters[0].Resources.MaterialPath = parityGraphPath.string();
            const auto graphWrap = renderMG();
            if (!check(sum(graphWrap, 0, resolution, 0) > 500 && maxDiff(flatWrap, graphWrap) <= 4,
                       "VolumetricWrap Flat vs MaterialGraph particle pixel parity within <= 4/255"))
                return false;

            // StandardPBR MaterialGraph + MultiLightBuffer point light response
            mgInst->Emitters[0].Config.ShadingModel = ParticleShadingModel::StandardPBR;
            const auto pbrNoPoint = renderMG();
            auto ptEnt = mgScene->CreateEntity("MG Point Light");
            ptEnt.GetComponent<TransformComponent>().Translation = {0.0f, 0.0f, 1.5f};
            auto& pt = ptEnt.AddComponent<PointLightComponent>();
            pt.Color = {0.0f, 1.0f, 0.0f};
            pt.Intensity = 40.0f;
            pt.Radius = 10.0f;
            const auto pbrLit = renderMG();
            if (!check(sum(pbrLit, 0, resolution, 1) > sum(pbrNoPoint, 0, resolution, 1) + 500,
                       "StandardPBR MaterialGraph particle responds to MultiLightBuffer point light"))
                return false;
            mgScene->DestroyEntity(ptEnt);
            mgInst->Emitters[0].Config.LightingEnabled = false;
            mgInst->Emitters[0].Config.ShadingModel = ParticleShadingModel::Unlit;

            // 2. Live GPU proof of ParticleAge, ParticleVelocity, ParticleCustomData, SoftParticleFade & CameraDistanceFade
            const auto channelsGraphPath = captures / "mg_vfx_channels.axleasset";
            {
                auto doc = MaterialGraph::Create("MG_VFX_Channels");
                doc.Identity = 81000022ULL;
                doc.SurfaceType = "Transparent";
                doc.CullMode = "None";
                doc.DepthWrite = false;
                promoteOutput(doc);

                doc.Nodes.push_back(makeNode(2, "ParticleAge", {},
                    {{"age", MaterialValueType::Float2, {}, {}}, {"normalized", MaterialValueType::Float, {}, {}}, {"seconds", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(3, "ParticleVelocity", {},
                    {{"velocity", MaterialValueType::Float4, {}, {}}, {"xyz", MaterialValueType::Float3, {}, {}}, {"speed", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(4, "ParticleCustomData", {}, {{"data", MaterialValueType::Float4, {}, {}}}));
                doc.Nodes.push_back(makeNode(5, "SoftParticleFade", {addPinF("depthDistance", 1.0f)}, {{"fade", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(6, "CameraDistanceFade",
                    {addPinF("nearStart", 1.0f), addPinF("nearEnd", 2.0f), addPinF("farStart", 10.0f), addPinF("farEnd", 20.0f)},
                    {{"fade", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(7, "Multiply", {addPinF("a", 0.0f), addPinF("b", 0.25f)}, {{"result", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(8, "Split",
                    {{"in", MaterialValueType::Float4, MaterialValue{MaterialValueType::Float4, {0, 0, 0, 0}}, {}}},
                    {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}, {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(9, "Combine",
                    {addPinF("r", 0), addPinF("g", 0), addPinF("b", 0), addPinF("a", 1)},
                    {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"rg", MaterialValueType::Float2, {}, {}}}));
                doc.Nodes.push_back(makeNode(10, "Multiply", {addPinF("a", 1.0f), addPinF("b", 1.0f)}, {{"result", MaterialValueType::Float, {}, {}}}));
                doc.Connections = {
                    {{3, "speed"}, {7, "a"}, {}},
                    {{4, "data"}, {8, "in"}, {}},
                    {{2, "normalized"}, {9, "r"}, {}},
                    {{7, "result"}, {9, "g"}, {}},
                    {{8, "b"}, {9, "b"}, {}},
                    {{9, "rgb"}, {1, "BaseColor"}, {}},
                    {{5, "fade"}, {10, "a"}, {}},
                    {{6, "fade"}, {10, "b"}, {}},
                    {{10, "result"}, {1, "Opacity"}, {}}
                };
                if (!check(MaterialGraph::Save(channelsGraphPath, doc), "Save MG_VFX_Channels graph")) return false;
            }
            mgInst->Emitters[0].Resources.MaterialPath = channelsGraphPath.string();
            spawnOne({1, 1, 1, 1}, {0, 3.0f, 0}, {0.0f, 0.0f, 0.85f, 0.0f}, 11u, 2.0f);
            const auto age0 = renderMG();
            mgInst->Emitters[0].System->GetPool().GetAges()[0] = 1.5f; // normalized age = 0.75
            const auto ageLate = renderMG();
            if (!check(sum(ageLate, 0, resolution, 0) > sum(age0, 0, resolution, 0) + 1000 &&
                       sum(age0, 0, resolution, 1) > 1000 && sum(age0, 0, resolution, 2) > 1000,
                       "ParticleAge, ParticleVelocity and ParticleCustomData drive live MaterialGraph shader channels"))
                return false;

            // CameraDistanceFade reduces alpha/energy at equal distance and at center pixel when entering near fade zone
            camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 1.4f), glm::vec3(0), glm::vec3(0, 1, 0)), glm::vec3(0, 0, 1.4f));
            mgInst->Emitters[0].Resources.MaterialPath = parityGraphPath.string();
            const auto nearUnfaded = renderMG();
            mgInst->Emitters[0].Resources.MaterialPath = channelsGraphPath.string();
            const auto nearFaded = renderMG();
            const uint32_t midIdx = ((resolution / 2) * resolution + (resolution / 2)) * 4u;
            if (!check(sum(nearFaded, 0, resolution, 2) * 2 < sum(nearUnfaded, 0, resolution, 2) &&
                       nearFaded[midIdx + 2] + 40u < age0[midIdx + 2],
                       "CameraDistanceFade attenuates MaterialGraph particle near camera"))
                return false;
            camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 4.0f), glm::vec3(0), glm::vec3(0, 1, 0)), glm::vec3(0, 0, 4.0f));

            // SoftParticleFade attenuates against opaque geometry
            auto mgOcc = mgScene->CreateEntity("MG Soft Occluder");
            mgOcc.AddComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
            mgOcc.GetComponent<TransformComponent>().Translation = {0.0f, 0.0f, -0.35f};
            mgOcc.GetComponent<TransformComponent>().Scale = {0.8f, 0.8f, 0.05f};
            auto& mgOccMat = mgOcc.AddComponent<MaterialComponent>();
            mgOccMat.AlbedoColor = {0, 0, 0, 1};
            mgOccMat.EnableSpecularHighlights = false;
            mgOccMat.EnableEnvironmentReflections = false;
            const auto softMG = renderMG();
            if (!check(sum(softMG, 0, resolution, 2) + 500 < sum(age0, 0, resolution, 2),
                       "SoftParticleFade attenuates MaterialGraph particle against OpaqueSceneDepth"))
                return false;
            mgScene->DestroyEntity(mgOcc);

            // ParticleRandom varies deterministically with ParticleUID
            const auto randomGraphPath = captures / "mg_vfx_random.axleasset";
            {
                auto doc = MaterialGraph::Create("MG_VFX_Random");
                doc.Identity = 81000033ULL;
                doc.SurfaceType = "Transparent";
                doc.CullMode = "None";
                doc.DepthWrite = false;
                promoteOutput(doc);
                doc.Nodes.push_back(makeNode(2, "ParticleRandom", {}, {{"random", MaterialValueType::Float4, {}, {}}}));
                doc.Nodes.push_back(makeNode(3, "Split",
                    {{"in", MaterialValueType::Float4, MaterialValue{MaterialValueType::Float4, {0, 0, 0, 0}}, {}}},
                    {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}, {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}}));
                doc.Nodes.push_back(makeNode(4, "Combine",
                    {addPinF("r", 0), addPinF("g", 0), addPinF("b", 0), addPinF("a", 1)},
                    {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"rg", MaterialValueType::Float2, {}, {}}}));
                doc.Connections = {
                    {{2, "random"}, {3, "in"}, {}},
                    {{3, "r"}, {4, "r"}, {}},
                    {{3, "g"}, {4, "g"}, {}},
                    {{3, "b"}, {4, "b"}, {}},
                    {{4, "rgb"}, {1, "BaseColor"}, {}}
                };
                if (!check(MaterialGraph::Save(randomGraphPath, doc), "Save MG_VFX_Random")) return false;
            }
            mgInst->Emitters[0].Resources.MaterialPath = randomGraphPath.string();
            spawnOne({1, 1, 1, 1}, {0, 0, 0}, {0, 0, 0, 0}, 17u, 2.0f);
            const auto rndA = renderMG();
            spawnOne({1, 1, 1, 1}, {0, 0, 0}, {0, 0, 0, 0}, 991u, 2.0f);
            const auto rndB = renderMG();
            if (!check(rndA != rndB, "ParticleRandom produces distinct deterministic output per ParticleUID"))
                return false;

            // 3. FlipbookUV + FroxelFog + SortLayer < 0 + Multi-Camera + Broken Graph Resilience
            auto fogEnt = mgScene->CreateEntity("MG Fog");
            auto& fog = fogEnt.AddComponent<VolumetricFogComponent>();
            fog.Enabled = true;
            fog.Density = 0.25f;
            fog.Color = {0.1f, 0.5f, 1.0f};
            fog.Intensity = 2.0f;
            settings.EnableVolumetricFog = true;
            mgInst->Emitters[0].Resources.MaterialPath = parityGraphPath.string();
            mgInst->Emitters[0].Config.TextureCols = 2;
            mgInst->Emitters[0].Config.TextureRows = 1;
            mgInst->Emitters[0].Config.SortLayer = -1;
            mgInst->Emitters[0].Config.BlendMode = ParticleBlendMode::PremultipliedAlpha;
            spawnOne({0.9f, 0.2f, 0.1f, 0.8f});
            const auto fogPremul = renderMG();
            if (!check(sum(fogPremul, 0, resolution, 0) > 1000 && sum(fogPremul, 0, resolution, 2) > 500,
                       "MaterialGraph particle integrates PremultipliedAlpha + FroxelFog + SortLayer < 0"))
                return false;
            PerspectiveCamera camera2(45.0f, 1.0f, 0.1f, 100.0f);
            camera2.SetViewMatrix(glm::lookAt(glm::vec3(1.0f, 0.2f, 4.0f), glm::vec3(0), glm::vec3(0, 1, 0)), glm::vec3(1.0f, 0.2f, 4.0f));
            renderer.RenderScene(mgScene, camera2, renderTarget, renderDepth, settings);

            const auto badGraphPath = captures / "mg_vfx_broken.axleasset";
            FileSystem::WriteTextFileAtomically(badGraphPath,
                "# AxleFileIdentity: 1 9123456\nMaterial {\n    schemaVersion: 1\n    type: \"Graph\"\n    invalid syntax\n");
            mgInst->Emitters[0].Config.BlendMode = ParticleBlendMode::AlphaBlend;
            mgInst->Emitters[0].Config.SortLayer = 0;
            mgInst->Emitters[0].Resources.MaterialPath = badGraphPath.string();
            const auto brokenPx = renderMG();
            if (!check(sum(brokenPx, 0, resolution, 0) > 1000 &&
                       !renderer.GetDiagnostics().GetFrame().Fallbacks.empty(),
                       "Broken MaterialGraph records fallback diagnostic and renders safe flat fallback"))
                return false;
            settings.EnableVolumetricFog = false;

            // =====================================================================
            // M20-B2.3: Native Ribbons, 64B Indexed Mesh Particles & Linear Flipbook
            // =====================================================================
            {
                // A. Linear-Space Flipbook (M20-06.3): 3x2 sRGB TGA atlas
                const auto atlasPath = captures / "m20_flipbook_3x2.tga";
                {
                    constexpr uint32_t kAtlasW = 24, kAtlasH = 16, kCellW = 8, kCellH = 8;
                    uint8_t header[18] = {};
                    header[2] = 2; // Uncompressed true-color
                    header[12] = static_cast<uint8_t>(kAtlasW & 0xffu);
                    header[13] = static_cast<uint8_t>((kAtlasW >> 8) & 0xffu);
                    header[14] = static_cast<uint8_t>(kAtlasH & 0xffu);
                    header[15] = static_cast<uint8_t>((kAtlasH >> 8) & 0xffu);
                    header[16] = 32;
                    header[17] = 0x28; // Top-down RGBA (BGRA order in TGA)
                    // Cells in top-to-bottom row-major order (cols=3, rows=2):
                    // 0: sRGB(255,0,0) -> lin(1,0,0), 1: sRGB(0,188,0) -> lin(0,0.50289,0)
                    // 2: sRGB(0,0,255), 3: sRGB(255,255,0), 4: sRGB(0,255,255), 5: sRGB(255,0,255)
                    const std::array<std::array<uint8_t, 4>, 6> cellRGBA = {{
                        {255, 0, 0, 255},
                        {0, 188, 0, 255},
                        {0, 0, 255, 255},
                        {255, 255, 0, 255},
                        {0, 255, 255, 255},
                        {255, 0, 255, 255}
                    }};
                    std::ofstream tgaFile(atlasPath, std::ios::binary);
                    tgaFile.write(reinterpret_cast<const char*>(header), 18);
                    for (uint32_t y = 0; y < kAtlasH; ++y) {
                        const uint32_t cellRow = y / kCellH;
                        for (uint32_t x = 0; x < kAtlasW; ++x) {
                            const uint32_t cellCol = x / kCellW;
                            const auto& c = cellRGBA[cellRow * 3u + cellCol];
                            const uint8_t bgra[4] = {c[2], c[1], c[0], c[3]};
                            tgaFile.write(reinterpret_cast<const char*>(bgra), 4);
                        }
                    }
                    if (!check(bool(tgaFile), "Write 3x2 sRGB flipbook TGA atlas")) return false;
                }

                auto srgbToLinear = [](float c) -> float {
                    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
                };
                const float linG1 = srgbToLinear(188.0f / 255.0f);

                auto flipScene = std::make_shared<Scene>();
                auto flipEnt = flipScene->CreateEntity("M20 Linear Flipbook");
                auto& flipComp = flipEnt.AddComponent<VFXComponent>();
                ParticleEffectDefinition flipDef;
                flipDef.SchemaVersion = 3;
                flipDef.Name = "M20Flipbook";
                EmitterDefinition fEm;
                fEm.Id = "flip";
                fEm.Name = "Flip";
                fEm.Config.EmissionRate = 0.0f;
                fEm.Config.ColorOverLifetime = { glm::vec4(1.0f), glm::vec4(1.0f) };
                fEm.Config.AlphaOverLifetime = FloatCurve(1.0f, 1.0f);
                fEm.Config.SizeOverLifetime = FloatCurve(1.0f, 1.0f);
                fEm.Config.LightingEnabled = false;
                fEm.Config.ShadingModel = ParticleShadingModel::Unlit;
                fEm.Config.SoftnessDistance = 0.0f;
                fEm.Config.NearFadeEnabled = false;
                fEm.Config.FarFadeEnabled = false;
                fEm.Config.Modules.TextureSheet = true;
                fEm.Config.TextureCols = 3;
                fEm.Config.TextureRows = 2;
                fEm.Config.TotalFrames = 6;
                fEm.Config.AnimationCycles = 1.0f;
                fEm.Config.SubFrameBlending = true;
                fEm.Config.FlipbookLoopMode = ParticleFlipbookLoopMode::Wrap;
                fEm.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                fEm.Resources.UseTexture = true;
                fEm.Resources.TexturePath = atlasPath.string();
                flipDef.Emitters.push_back(fEm);
                flipComp.SetInlineDefinition(flipDef);

                const auto flipHandle = flipScene->GetVFXSystem().EnsureInstance(*flipScene, static_cast<entt::entity>(flipEnt));
                auto* flipInst = flipScene->GetVFXSystem().GetInstance(flipHandle);
                if (!check(flipInst && !flipInst->Emitters.empty(), "Instantiate linear flipbook fixture")) return false;

                SceneRenderSettings flipSettings = settings;
                flipSettings.EnableToneMapping = false;
                flipSettings.EnableBloom = false;
                flipSettings.ClearColor = {0, 0, 0, 1};
                camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 4.0f), glm::vec3(0), glm::vec3(0, 1, 0)), glm::vec3(0, 0, 4.0f));

                for (float w : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
                    auto& pool = flipInst->Emitters[0].System->GetPool();
                    pool.Reset();
                    ParticleSpawnData sp;
                    sp.Position = {0, 0, 0};
                    sp.StartSize = sp.EndSize = 2.0f;
                    sp.StartColor = sp.EndColor = {1, 1, 1, 1};
                    sp.Lifetime = 6.0f;
                    pool.Spawn(sp);
                    flipScene->GetVFXSystem().UpdateSingleInstance(flipHandle, std::max(1e-4f, w));

                    renderer.RenderScene(flipScene, camera, renderTarget, renderDepth, flipSettings);
                    const auto rw = renderTarget->GetWidth(), rh = renderTarget->GetHeight();
                    const auto lay = GetVFXReadbackLayout(rw, rh, false);
                    if (!copy.Reset() || !copy.Begin()) return false;
                    copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                    nri::TextureDataLayoutDesc tl{}; tl.rowPitch = lay.RowPitch; tl.slicePitch = lay.SlicePitch;
                    nri::TextureRegionDesc rg{}; rg.width = rw; rg.height = rh; rg.depth = 1;
                    copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *renderTarget->GetNative(), rg);
                    copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                    if (!copy.End() || !copy.Submit()) return false;
                    device.WaitIdle();
                    auto* mapped = static_cast<const uint8_t*>(readback.Map());
                    if (!mapped) return false;
                    const uint8_t* cpx = mapped + (rh / 2) * lay.RowPitch + (rw / 2) * 4;
                    const uint8_t actualR = cpx[0], actualG = cpx[1], actualB = cpx[2];
                    readback.Unmap();

                    const int expR = static_cast<int>(std::lround((1.0f - w) * 255.0f));
                    const int expG = static_cast<int>(std::lround(w * linG1 * 255.0f));
                    if (!check(std::abs(int(actualR) - expR) <= 2 &&
                               std::abs(int(actualG) - expG) <= 2 &&
                               actualB == 0,
                               "M20-06.3 Linear-space flipbook blend matches linear RGB <= 2/255 with zero neighbor bleed")) {
                        std::cerr << "    w=" << w << " actual=(" << int(actualR) << "," << int(actualG) << "," << int(actualB)
                                  << ") expected=(" << expR << "," << expG << ",0)\n";
                        return false;
                    }
                }

                // Clamp mode near end-of-life holds final cell 5: (255, 0, 255)
                flipInst->Emitters[0].Config.FlipbookLoopMode = ParticleFlipbookLoopMode::Clamp;
                flipInst->Emitters[0].Config.AnimationCycles = 2.0f;
                flipInst->Emitters[0].System->SetConfig(flipInst->Emitters[0].Config);
                {
                    auto& pool = flipInst->Emitters[0].System->GetPool();
                    pool.Reset();
                    ParticleSpawnData sp;
                    sp.Position = {0, 0, 0};
                    sp.StartSize = sp.EndSize = 2.0f;
                    sp.StartColor = sp.EndColor = {1, 1, 1, 1};
                    sp.Lifetime = 1.0f;
                    pool.Spawn(sp);
                    flipScene->GetVFXSystem().UpdateSingleInstance(flipHandle, 0.9f);
                    renderer.RenderScene(flipScene, camera, renderTarget, renderDepth, flipSettings);
                    const auto rw = renderTarget->GetWidth(), rh = renderTarget->GetHeight();
                    const auto lay = GetVFXReadbackLayout(rw, rh, false);
                    if (!copy.Reset() || !copy.Begin()) return false;
                    copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                    nri::TextureDataLayoutDesc tl{}; tl.rowPitch = lay.RowPitch; tl.slicePitch = lay.SlicePitch;
                    nri::TextureRegionDesc rg{}; rg.width = rw; rg.height = rh; rg.depth = 1;
                    copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *renderTarget->GetNative(), rg);
                    copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                    if (!copy.End() || !copy.Submit()) return false;
                    device.WaitIdle();
                    auto* mapped = static_cast<const uint8_t*>(readback.Map());
                    const uint8_t* cpx = mapped + (rh / 2) * lay.RowPitch + (rw / 2) * 4;
                    const bool okClamp = (cpx[0] > 240 && cpx[1] < 10 && cpx[2] > 240);
                    readback.Unmap();
                    if (!check(okClamp, "M20-06.3 Flipbook Clamp holds cell 5 magenta at end of life")) return false;
                }

                // B. Native Ribbon Strips (M20-05.1): Flat + MaterialGraph + Teleport cut break
                auto ribScene = std::make_shared<Scene>();
                auto ribEnt = ribScene->CreateEntity("M20 Ribbon");
                auto& ribComp = ribEnt.AddComponent<VFXComponent>();
                ParticleEffectDefinition ribDef;
                ribDef.SchemaVersion = 3;
                ribDef.Name = "M20Ribbon";
                EmitterDefinition rEm;
                rEm.Id = "rib";
                rEm.Name = "Rib";
                rEm.OutputKind = VFXOutputKind::Ribbon;
                rEm.Config.EmissionRate = 0.0f;
                rEm.Config.ColorOverLifetime = { glm::vec4(1.0f), glm::vec4(1.0f) };
                rEm.Config.AlphaOverLifetime = FloatCurve(1.0f, 1.0f);
                rEm.Config.SizeOverLifetime = FloatCurve(1.0f, 1.0f);
                rEm.Config.LightingEnabled = false;
                rEm.Config.ShadingModel = ParticleShadingModel::Unlit;
                rEm.Config.SoftnessDistance = 0.0f;
                rEm.Config.NearFadeEnabled = false;
                rEm.Config.FarFadeEnabled = false;
                rEm.Config.Ribbon.Width = 0.7f;
                rEm.Config.Ribbon.MinVertexDistance = 0.05f;
                rEm.Config.Ribbon.UVMode = VFXRibbonUVMode::Stretch;
                rEm.Resources.UseTexture = false;
                ribDef.Emitters.push_back(rEm);
                ribComp.SetInlineDefinition(ribDef);

                const auto ribHandle = ribScene->GetVFXSystem().EnsureInstance(*ribScene, static_cast<entt::entity>(ribEnt));
                auto* ribInst = ribScene->GetVFXSystem().GetInstance(ribHandle);
                if (!check(ribInst && !ribInst->Emitters.empty(), "Instantiate ribbon fixture")) return false;

                auto feedRibbonPoint = [&](const glm::vec3& pos) {
                    auto& p = ribInst->Emitters[0].System->GetPool();
                    if (p.GetActiveCount() == 0) {
                        ParticleSpawnData sp;
                        sp.ParticleUID = 101u;
                        sp.Position = pos;
                        sp.StartColor = sp.EndColor = {1.0f, 0.1f, 0.0f, 1.0f};
                        sp.Lifetime = 5.0f;
                        p.Spawn(sp);
                    } else {
                        p.GetPositions()[0] = pos;
                    }
                    ribScene->GetVFXSystem().UpdateSingleInstance(ribHandle, 1.0f / 60.0f);
                };
                feedRibbonPoint({-1.4f, 0.0f, 0.0f});
                feedRibbonPoint({ 0.0f, 0.0f, 0.0f});
                feedRibbonPoint({ 1.4f, 0.0f, 0.0f});

                auto readbackTarget = [&](RHITexture* tgt) {
                    const auto rw = tgt->GetWidth(), rh = tgt->GetHeight();
                    const auto lay = GetVFXReadbackLayout(rw, rh, false);
                    std::vector<uint8_t> px;
                    if (!copy.Reset() || !copy.Begin()) return px;
                    copy.TransitionTexture(tgt->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                    nri::TextureDataLayoutDesc tl{}; tl.rowPitch = lay.RowPitch; tl.slicePitch = lay.SlicePitch;
                    nri::TextureRegionDesc rg{}; rg.width = rw; rg.height = rh; rg.depth = 1;
                    copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *tgt->GetNative(), rg);
                    copy.TransitionTexture(tgt->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                    if (!copy.End() || !copy.Submit()) return px;
                    device.WaitIdle();
                    auto* mapped = static_cast<const uint8_t*>(readback.Map());
                    if (!mapped) return px;
                    px.resize(rw * rh * 4);
                    for (uint32_t y = 0; y < rh; ++y) std::memcpy(px.data() + y * rw * 4, mapped + y * lay.RowPitch, rw * 4);
                    readback.Unmap();
                    return px;
                };

                renderer.RenderScene(ribScene, camera, renderTarget, renderDepth, flipSettings);
                const auto ribFlatPx = readbackTarget(renderTarget);
                if (!check(sum(ribFlatPx, 0, resolution, 0) > 1000,
                           "M20-05.1 Native Ribbon renders via Flat VFX vertex-pulling path"))
                    return false;

                ribInst->Emitters[0].Resources.MaterialPath = parityGraphPath.string();
                renderer.RenderScene(ribScene, camera, renderTarget, renderDepth, flipSettings);
                const auto ribGraphPx = readbackTarget(renderTarget);
                if (!check(sum(ribGraphPx, 0, resolution, 0) > 1000,
                           "M20-05.1 Native Ribbon renders via M16 MaterialGraph ParticleRibbonVertex path"))
                    return false;

                // Teleport break gap test: two disjoint segments on left & right with zero bridge across x=0
                ribInst->Emitters[0].Resources.MaterialPath.clear();
                ribInst->Emitters[0].System->GetPool().Reset();
                ribInst->Emitters[0].RibbonBuilder.Reset();
                feedRibbonPoint({-1.5f, 0.0f, 0.0f});
                feedRibbonPoint({-0.9f, 0.0f, 0.0f});
                ribInst->Emitters[0].RibbonBuilder.NotifyTeleportCut();
                feedRibbonPoint({ 0.9f, 0.0f, 0.0f});
                feedRibbonPoint({ 1.5f, 0.0f, 0.0f});
                renderer.RenderScene(ribScene, camera, renderTarget, renderDepth, flipSettings);
                const auto ribGapPx = readbackTarget(renderTarget);
                uint64_t midGapSum = 0;
                for (uint32_t y = 56; y < 72; ++y) {
                    for (uint32_t x = 62; x < 66; ++x) {
                        midGapSum += ribGapPx[(y * resolution + x) * 4];
                    }
                }
                if (!check(sum(ribGapPx, 10, 46, 0) > 200 &&
                           sum(ribGapPx, 82, 118, 0) > 200 &&
                           midGapSum == 0,
                           "M20-05.1 Ribbon teleport break leaves clean gap at midpoint"))
                    return false;

                // C. 64B Indexed Mesh Particles (M20-06.1):
                //    ForwardOpaquePass (Flat + MaterialGraph), Shadows, SurfaceNormals, MotionVectors, RHIObjectPicker, Translucent + Lease survival
                auto meshScene = std::make_shared<Scene>();
                auto mSun = meshScene->CreateEntity("M20 Mesh Sun");
                auto& mSunL = mSun.AddComponent<DirectionalLightComponent>();
                mSunL.CastShadows = true;
                mSunL.Intensity = 6.0f;
                mSunL.AmbientIntensity = 0.05f;
                mSunL.ShadowBias = 0.001f;
                mSun.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(-glm::half_pi<float>(), 0.0f, 0.0f));

                auto floorEnt = meshScene->CreateEntity("Shadow Receiver Floor");
                floorEnt.AddComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                floorEnt.GetComponent<TransformComponent>().Translation = {0.0f, -1.5f, 0.0f};
                floorEnt.GetComponent<TransformComponent>().Scale = {5.0f, 0.2f, 5.0f};
                auto& floorMat = floorEnt.AddComponent<MaterialComponent>();
                floorMat.AlbedoColor = {1.0f, 1.0f, 1.0f, 1.0f};
                floorMat.Roughness = 0.9f;
                floorMat.EnableEnvironmentReflections = false;

                auto meshEnt = meshScene->CreateEntity("M20 Mesh Particle Caster");
                const uint32_t meshEntID = static_cast<uint32_t>(static_cast<entt::entity>(meshEnt));
                const UUID meshEntUUID = meshEnt.GetComponent<IDComponent>().ID;
                auto& meshComp = meshEnt.AddComponent<VFXComponent>();
                ParticleEffectDefinition meshDef;
                meshDef.SchemaVersion = 3;
                meshDef.Name = "M20MeshParticle";
                const auto opaqueMeshMatPath = (captures / "m20_mesh_opaque.axleasset").string();
                {
                    Material mMat("M20MeshOpaque");
                    mMat.SetSurfaceType(SurfaceType::Cutout);
                    mMat.SetAlphaCutoff(0.0f);
                    if (!check(mMat.Save(opaqueMeshMatPath), "Save M20MeshOpaque material")) return false;
                }
                EmitterDefinition mEm;
                mEm.Id = "mesh";
                mEm.Name = "Mesh";
                mEm.OutputKind = VFXOutputKind::Mesh;
                mEm.MeshRef = "builtin://cube";
                mEm.Config.EmissionRate = 0.0f;
                mEm.Config.ColorOverLifetime = { glm::vec4(1.0f), glm::vec4(1.0f) };
                mEm.Config.AlphaOverLifetime = FloatCurve(1.0f, 1.0f);
                mEm.Config.SizeOverLifetime = FloatCurve(1.0f, 1.0f);
                mEm.Config.BlendMode = ParticleBlendMode::Cutout;
                mEm.Config.CastShadows = false;
                mEm.Config.Enable3DOrientation = true;
                mEm.Config.StartScale3D = {1.5f, 1.5f, 1.5f};
                mEm.Config.ShadingModel = ParticleShadingModel::VolumetricWrap;
                mEm.Config.LightingEnabled = true;
                mEm.Resources.UseTexture = false;
                mEm.Resources.MaterialPath = opaqueMeshMatPath;
                meshDef.Emitters.push_back(mEm);
                meshComp.SetInlineDefinition(meshDef);

                const auto meshHandle = meshScene->GetVFXSystem().EnsureInstance(*meshScene, static_cast<entt::entity>(meshEnt));
                auto* meshInst = meshScene->GetVFXSystem().GetInstance(meshHandle);
                if (!check(meshInst && !meshInst->Emitters.empty(), "Instantiate 64B mesh particle fixture")) return false;
                {
                    auto& p = meshInst->Emitters[0].System->GetPool();
                    ParticleSpawnData sp;
                    sp.ParticleUID = 5001u;
                    sp.Position = {0.0f, 0.4f, 0.0f};
                    sp.StartSize = sp.EndSize = 1.5f;
                    sp.StartColor = sp.EndColor = {0.9f, 0.2f, 0.1f, 1.0f};
                    sp.Lifetime = 5.0f;
                    p.Spawn(sp);
                    p.GetScale3D()[0] = {1.5f, 1.5f, 1.5f};
                    p.GetHas3DTransforms()[0] = 1u;
                }

                // Shadow check: CastShadows=false vs CastShadows=true
                camera.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 1.2f, 4.5f), glm::vec3(0.0f, -1.2f, 0.0f), glm::vec3(0, 1, 0)),
                                     glm::vec3(0.0f, 1.2f, 4.5f));
                SceneRenderSettings shSettings = settings;
                shSettings.EnableShadows = true;
                shSettings.EnableToneMapping = false;
                shSettings.EnableBloom = false;
                shSettings.ClearColor = {0, 0, 0, 1};
                renderer.RenderScene(meshScene, camera, renderTarget, renderDepth, shSettings);
                const auto noShadowPx = readbackTarget(renderTarget);

                meshInst->Emitters[0].Config.CastShadows = true;
                meshInst->Emitters[0].System->SetConfig(meshInst->Emitters[0].Config);
                renderer.RenderScene(meshScene, camera, renderTarget, renderDepth, shSettings);
                const auto withShadowPx = readbackTarget(renderTarget);

                auto sumFloorRect = [&](const std::vector<uint8_t>& px) {
                    uint64_t s = 0;
                    for (uint32_t y = 80; y < 120; ++y) {
                        for (uint32_t x = 44; x < 84; ++x) {
                            const size_t o = (y * resolution + x) * 4;
                            s += px[o] + px[o + 1] + px[o + 2];
                        }
                    }
                    return s;
                };
                if (!check(sumFloorRect(withShadowPx) + 200 < sumFloorRect(noShadowPx),
                           "M20-06.1 Opaque 64B mesh particle casts measurable shadow onto receiver")) {
                    return false;
                }

                // ForwardOpaquePass MaterialGraph parity on opaque mesh particle + SurfaceNormals + MotionVectors + Picker
                meshScene->DestroyEntity(floorEnt);
                camera.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                     glm::vec3(0.0f, 0.0f, 4.0f));
                const auto opaqueMeshGraphPath = captures / "mg_vfx_opaque_mesh.axleasset";
                {
                    auto doc = MaterialGraph::Create("MG_VFX_OpaqueMesh");
                    doc.Identity = 81000044ULL;
                    doc.SurfaceType = "Opaque";
                    doc.CullMode = "None";
                    doc.DepthWrite = true;
                    promoteOutput(doc);
                    doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                        {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"a", MaterialValueType::Float, {}, {}}}));
                    doc.Connections = {
                        {{2, "rgb"}, {1, "BaseColor"}, {}},
                        {{1, "Opacity"}, {1, "Opacity"}, {}}
                    };
                    // Wire constant 1.0 to Opacity cleanly
                    doc.Connections.clear();
                    doc.Nodes[0].Inputs[6].Default = MaterialValue{MaterialValueType::Float, {1.0f}};
                    doc.Connections = {{{2, "rgb"}, {1, "BaseColor"}, {}}};
                    if (!check(MaterialGraph::Save(opaqueMeshGraphPath, doc), "Save MG_VFX_OpaqueMesh")) return false;
                }

                // RHIObjectPicker for opaque 64B mesh particle
                meshInst->Emitters[0].Resources.MaterialPath = opaqueMeshMatPath;
                {
                    auto& p = meshInst->Emitters[0].System->GetPool();
                    p.Reset();
                    ParticleSpawnData sp;
                    sp.ParticleUID = 6001u;
                    sp.Position = {0.0f, 0.0f, 0.0f};
                    sp.StartSize = sp.EndSize = 1.5f;
                    sp.StartColor = sp.EndColor = {0.9f, 0.1f, 0.1f, 1.0f};
                    sp.Lifetime = 5.0f;
                    p.Spawn(sp);
                    p.GetScale3D()[0] = {1.5f, 1.5f, 1.5f};
                    p.GetHas3DTransforms()[0] = 1u;

                    RHIObjectPicker picker;
                    if (!check(picker.Init(device), "Init RHIObjectPicker")) return false;
                    const RenderWorld wPick = ExtractRenderWorld(*meshScene);
                    const auto pickRes = picker.PickDetailed(wPick, camera, resolution, resolution, resolution / 2, resolution / 2);
                    picker.Shutdown();
                    if (!check(pickRes.Valid && pickRes.EntityID == meshEntID && pickRes.StableUUID == meshEntUUID,
                               "M20-06.1 RHIObjectPicker identifies owning entity EntityID + StableUUID for opaque 64B mesh particle")) {
                        return false;
                    }
                }

                // SurfaceNormals + MotionVectors (newborn vs moving velocity check) + MaterialGraph Opaque forward
                SceneRenderSettings gSettings = flipSettings;
                gSettings.EnableGTAO = true;
                gSettings.EnableTAA = true;
                gSettings.EnableShadows = false;
                const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
                const auto gEffective = ViewTargetContract::ResolveEffectiveSettings(
                    backendPolicy.ResolveSettings(gSettings), false, true, nullptr);
                ViewTargetContract::ViewTargetPolicyInput gTi{};
                gTi.Width = resolution;
                gTi.Height = resolution;
                gTi.ColorFormat = RHITextureFormat::RGBA8_UNORM;
                gTi.DepthFormat = RHITextureFormat::D32_FLOAT;
                gTi.EnableDepth = true;
                gTi.OwnPrimary = false;
                gTi.IsSubCapture = false;
                gTi.WantsSubsurface = false;
                const RHIViewTargetDesc vtDesc = ViewTargetContract::BuildViewTargetDesc(gEffective, gTi);
                auto vt = std::make_shared<RHIViewTargets>();
                if (!check(vt->Configure(vtDesc, renderTarget, renderDepth, FroxelHistoryPolicy::AllowStaticFog), "Configure RHIViewTargets for SurfaceNormal + MotionVectors")) return false;
                meshInst->Emitters[0].Resources.MaterialPath = opaqueMeshGraphPath.string();
                {
                    auto& p = meshInst->Emitters[0].System->GetPool();
                    p.Reset();
                    ParticleSpawnData sp;
                    sp.ParticleUID = 7001u;
                    sp.Position = {0.0f, 0.0f, 0.0f};
                    sp.Velocity = {6.0f, 0.0f, 0.0f};
                    sp.StartSize = sp.EndSize = 1.5f;
                    sp.StartColor = sp.EndColor = {0.2f, 0.9f, 0.2f, 1.0f};
                    sp.Lifetime = 5.0f;
                    p.Spawn(sp);
                    p.GetScale3D()[0] = {1.5f, 1.5f, 1.5f};
                    p.GetHas3DTransforms()[0] = 1u;

                    // Frame 1 seeds temporal history
                    renderer.RenderScene(meshScene, camera, renderTarget, renderDepth, gSettings, nullptr, vt);
                    const auto normPx = [&]() -> std::vector<uint8_t> {
                        auto* nt = vt->Get(RHIViewTarget::ScreenNormal);
                        const auto lay = GetVFXReadbackLayout(resolution, resolution, true);
                        std::vector<uint8_t> out;
                        if (!nt || !copy.Reset() || !copy.Begin()) return out;
                        copy.TransitionTexture(nt->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                        nri::TextureDataLayoutDesc tl{}; tl.rowPitch = lay.RowPitch; tl.slicePitch = lay.SlicePitch;
                        nri::TextureRegionDesc rg{}; rg.width = resolution; rg.height = resolution; rg.depth = 1;
                        copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *nt->GetNative(), rg);
                        copy.TransitionTexture(nt->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                        if (!copy.End() || !copy.Submit()) return out;
                        device.WaitIdle();
                        auto* m = static_cast<const uint8_t*>(readback.Map());
                        if (!m) return out;
                        out.resize(resolution * resolution * 8);
                        for (uint32_t y = 0; y < resolution; ++y) std::memcpy(out.data() + y * resolution * 8, m + y * lay.RowPitch, resolution * 8);
                        readback.Unmap();
                        return out;
                    }();
                    if (!check(normPx.size() == resolution * resolution * 8, "Readback ScreenNormal")) return false;
                    uint16_t nh[4]{};
                    std::memcpy(nh, normPx.data() + ((resolution / 2) * resolution + (resolution / 2)) * 8, 8);
                    const glm::vec4 nVec(glm::unpackHalf1x16(nh[0]), glm::unpackHalf1x16(nh[1]),
                                         glm::unpackHalf1x16(nh[2]), glm::unpackHalf1x16(nh[3]));
                    const float nLen = glm::length(glm::vec3(nVec));
                    if (!check(nVec.w > 0.5f && nLen > 0.85f && nLen < 1.15f,
                               "M20-06.1 Opaque 64B mesh particle writes valid world normal into SurfaceNormal target")) {
                        return false;
                    }

                    // Frame 2: newborn particle (age = 0.0 <= dt) -> velocity spike prevented (~0, 0)
                    const auto rwVel = vt->GetVelocity();
                    auto readVelCenter = [&]() -> glm::vec2 {
                        const auto lay = GetVFXReadbackLayout(resolution, resolution, false);
                        if (!rwVel || !copy.Reset() || !copy.Begin()) return {99.0f, 99.0f};
                        copy.TransitionTexture(rwVel->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                        nri::TextureDataLayoutDesc tl{}; tl.rowPitch = lay.RowPitch; tl.slicePitch = lay.SlicePitch;
                        nri::TextureRegionDesc rg{}; rg.width = resolution; rg.height = resolution; rg.depth = 1;
                        copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *rwVel->GetNative(), rg);
                        copy.TransitionTexture(rwVel->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                        if (!copy.End() || !copy.Submit()) return {99.0f, 99.0f};
                        device.WaitIdle();
                        auto* m = static_cast<const uint8_t*>(readback.Map());
                        if (!m) return {99.0f, 99.0f};
                        uint16_t vh[2]{};
                        std::memcpy(vh, m + (resolution / 2) * lay.RowPitch + (resolution / 2) * 4, 4);
                        readback.Unmap();
                        return {glm::unpackHalf1x16(vh[0]), glm::unpackHalf1x16(vh[1])};
                    };
                    renderer.RenderScene(meshScene, camera, renderTarget, renderDepth, gSettings, nullptr, vt);
                    const glm::vec2 vNewborn = readVelCenter();
                    if (!check(std::abs(vNewborn.x) < 0.005f && std::abs(vNewborn.y) < 0.005f,
                               "M20-06.1 Newborn opaque 64B mesh particle clamps motion vector to zero (no velocity spike)")) {
                        return false;
                    }

                    // Frame 3: age > dt (0.5s) -> non-zero +X screen velocity matching +X motion
                    p.GetAges()[0] = 0.5f;
                    renderer.RenderScene(meshScene, camera, renderTarget, renderDepth, gSettings, nullptr, vt);
                    const glm::vec2 vMoving = readVelCenter();
                    if (!check(vMoving.x > 0.002f && std::abs(vMoving.y) < 0.005f,
                               "M20-06.1 Moving opaque 64B mesh particle emits accurate +X screen-space motion vector")) {
                        return false;
                    }
                }
                vt.reset();

                // Translucent mesh particle + in-flight mesh lease survival
                {
                    auto tempMesh = RHIMesh::CreateCube(1.0f);
                    auto worldLease = ExtractRenderWorld(*meshScene);
                    worldLease.VFX.Batches[0].IsOpaqueOrCutoutMesh = false;
                    worldLease.VFX.Batches[0].BlendMode = VFXBlendMode::AlphaBlend;
                    worldLease.VFX.Batches[0].MeshAsset = tempMesh;
                    worldLease.VFX.Batches[0].MeshView = tempMesh->CaptureView();
                    renderer.RenderWorldView(worldLease, camera, renderTarget, renderDepth, flipSettings);
                    worldLease.VFX.Batches[0].MeshAsset.reset();
                    worldLease.VFX.Batches[0].MeshView.reset();
                    tempMesh->Shutdown();
                    tempMesh.reset();
                    device.WaitIdle();
                    if (!check(GetRHIValidationErrorCount() == 0,
                               "M20-06.1 Translucent 64B mesh particle & in-flight lease survival produce 0 NRI errors"))
                        return false;
                }
            }
        }

        {
            // M20-C2.1 Bounded GPU Compute Simulation, Indirect Draw, Idempotence & CPU->GPU Collision Bridge
            SceneRenderSettings gpuSettings = settings;
            gpuSettings.EnableToneMapping = false;
            gpuSettings.EnableBloom = false;
            gpuSettings.EnableShadows = false;
            gpuSettings.ClearColor = {0.0f, 0.0f, 0.0f, 1.0f};

            auto readbackColorTarget = [&]() {
                const auto lay = GetVFXReadbackLayout(resolution, resolution, false);
                std::vector<uint8_t> px;
                if (!copy.Reset() || !copy.Begin()) return px;
                copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                nri::TextureDataLayoutDesc tl{};
                tl.rowPitch = lay.RowPitch;
                tl.slicePitch = lay.SlicePitch;
                nri::TextureRegionDesc tr{};
                tr.width = resolution;
                tr.height = resolution;
                tr.depth = 1;
                copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *renderTarget->GetNative(), tr);
                copy.TransitionTexture(renderTarget->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                if (!copy.End() || !copy.Submit()) return px;
                device.WaitIdle();
                if (const auto* mapped = static_cast<const uint8_t*>(readback.Map())) {
                    px.resize(resolution * resolution * 4);
                    for (uint32_t y = 0; y < resolution; ++y) {
                        std::memcpy(px.data() + y * resolution * 4, mapped + y * lay.RowPitch, resolution * 4);
                    }
                    readback.Unmap();
                }
                return px;
            };

            auto countLitPixels = [](const std::vector<uint8_t>& px, uint8_t minChannelSum = 12u) -> uint32_t {
                uint32_t hits = 0u;
                for (size_t i = 0; i + 3 < px.size(); i += 4) {
                    const uint32_t sum = static_cast<uint32_t>(px[i]) + px[i + 1] + px[i + 2];
                    if (sum >= minChannelSum) ++hits;
                }
                return hits;
            };

            camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                 glm::vec3(0.0f, 0.0f, 6.0f));

            // 1. Empty GPU Pool + Pool Conservation + Saturation Overflow + Expiry
            {
                auto gpuScene = std::make_shared<Scene>();
                auto ent = gpuScene->CreateEntity("GpuBoundedEmitter");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C21_Bounded");
                auto& ed = comp.InlineDefinition.Emitters[0];
                ed.RequestedRoute = VFXExecutionRoute::GPU;
                ed.OutputKind = VFXOutputKind::Billboard;
                ed.Config.MaxParticles = 64u;
                ed.Config.EmissionRate = 0.0f;
                ed.Config.Lifetime = {0.20f, 0.20f};
                ed.Config.StartSize = {0.5f, 0.5f};
                ed.Config.EndSize = {0.5f, 0.5f};
                ed.Config.InitialSpeed = {0.0f, 0.0f};
                ed.Config.GravityModifier = 0.0f;
                ed.Config.BlendMode = ParticleBlendMode::Additive;
                ed.Config.StartColor = {1.0f, 0.2f, 0.1f, 1.0f};
                ed.Config.ColorOverLifetime.SetSimple({1.0f, 0.2f, 0.1f, 1.0f}, {1.0f, 0.2f, 0.1f, 1.0f});

                gpuScene->OnRuntimeStart(nullptr);
                gpuScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                auto* inst = gpuScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                if (!check(inst && inst->Emitters.size() == 1 &&
                               inst->Emitters[0].ResolvedRoute == VFXExecutionRoute::GPU,
                           "M20-C2.1 Bounded GPU emitter resolves to GPU")) {
                    return false;
                }
                const uint64_t poolKey = inst->Emitters[0].GpuPoolKey;

                // Empty tick
                renderer.RenderScene(gpuScene, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbEmpty{};
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbEmpty) && rbEmpty.Valid &&
                               rbEmpty.Capacity == 64u && rbEmpty.AliveCount == 0u &&
                               rbEmpty.FreeCount == 64u && rbEmpty.IndirectInstanceNum == 0u,
                           "M20-C2.1 Empty GPU pool preserves Alive(0) + Free(64) == Capacity(64) and IndirectInstance(0)")) {
                    return false;
                }

                // Partial fill (32)
                gpuScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 32u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                gpuScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(gpuScene, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbHalf{};
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbHalf) && rbHalf.Valid &&
                               rbHalf.AliveCount == 32u && rbHalf.FreeCount == 32u &&
                               (rbHalf.AliveCount + rbHalf.FreeCount == rbHalf.Capacity) &&
                               rbHalf.IndirectInstanceNum == 32u,
                           "M20-C2.1 Partial fill (32) maintains Alive+Free==Capacity and IndirectInstance==32")) {
                    return false;
                }

                // Overflow saturation (burst 128 into remaining 32 slots -> clamp cleanly to 64 alive, 0 free)
                gpuScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 128u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                gpuScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(gpuScene, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbSat{};
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbSat) && rbSat.Valid &&
                               rbSat.AliveCount == 64u && rbSat.FreeCount == 0u &&
                               (rbSat.AliveCount + rbSat.FreeCount == rbSat.Capacity) &&
                               rbSat.IndirectInstanceNum == 64u,
                           "M20-C2.1 Overflow spawn saturates cleanly at Capacity(64) with Free==0")) {
                    return false;
                }

                // Expire existing 64 first, then test 1 tick idempotence on fresh particles
                for (int k = 0; k < 20; ++k) {
                    gpuScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                }
                renderer.RenderScene(gpuScene, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbExpired{};
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbExpired) && rbExpired.Valid &&
                               rbExpired.AliveCount == 0u && rbExpired.FreeCount == 64u &&
                               rbExpired.IndirectInstanceNum == 0u,
                           "M20-C2.1 Particle expiry reclaims all slots: Alive(0) + Free(64) == Capacity(64)")) {
                    return false;
                }

                gpuScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 10u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                gpuScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                auto worldSnap = ExtractRenderWorld(*gpuScene);
                (void)ResolveRenderWorldResources(worldSnap);
                renderer.RenderWorldView(worldSnap, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbIdem1{};
                (void)renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbIdem1);
                // Render exact same LogicalTickID twice (e.g. secondary view)
                renderer.RenderWorldView(worldSnap, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbIdem2{};
                (void)renderer.InspectVFXGpuPoolCountersForTest(poolKey, rbIdem2);
                if (!check(rbIdem1.Valid && rbIdem2.Valid &&
                               rbIdem1.AliveCount == 10u && rbIdem2.AliveCount == 10u &&
                               rbIdem1.FreeCount == 54u && rbIdem2.FreeCount == 54u,
                           "M20-C2.1 Duplicate view RenderWorldView with same LogicalTickID is strictly idempotent")) {
                    return false;
                }
                gpuScene->OnRuntimeStop(nullptr);
            }

            // 2. 512K Additive GPU Indirect Draw Parity with ZERO synchronous queue drains during RenderScene
            {
                auto stressScene = std::make_shared<Scene>();
                auto ent = stressScene->CreateEntity("Gpu512kStress");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C21_512K");
                auto& ed = comp.InlineDefinition.Emitters[0];
                ed.RequestedRoute = VFXExecutionRoute::GPU;
                ed.OutputKind = VFXOutputKind::Billboard;
                ed.Config.MaxParticles = 524288u;
                ed.Config.EmissionRate = 0.0f;
                ed.Config.Lifetime = {2.0f, 2.0f};
                ed.Config.StartSize = {0.35f, 0.35f};
                ed.Config.EndSize = {0.35f, 0.35f};
                ed.Config.InitialSpeed = {0.0f, 0.0f};
                ed.Config.GravityModifier = 0.0f;
                ed.Config.BlendMode = ParticleBlendMode::Additive;
                ed.Config.Shape.Type = ParticleEmitterShapeType::Box;
                ed.Config.Shape.BoxExtents = {1.5f, 1.5f, 0.2f};
                ed.Config.StartColor = {0.05f, 0.25f, 1.0f, 1.0f};
                ed.Config.ColorOverLifetime.SetSimple({0.05f, 0.25f, 1.0f, 1.0f}, {0.05f, 0.25f, 1.0f, 1.0f});
                ed.Config.Modules.Shape = true;
                ed.Config.Modules.Size = true;
                ed.Config.Modules.Color = true;

                stressScene->OnRuntimeStart(nullptr);
                device.WaitIdle(); // Ensure 3-slot frame rings have free slots before checking drain count

                stressScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 512000u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                stressScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);

                const uint64_t drainsBefore = device.GetQueueDrainCount();
                renderer.RenderScene(stressScene, camera, renderTarget, renderDepth, gpuSettings);
                const uint64_t drainsAfter = device.GetQueueDrainCount();

                auto* inst = stressScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                const uint64_t poolKey512 = inst->Emitters[0].GpuPoolKey;
                VFXGpuPoolCountersReadback rb512{};
                const auto px512 = readbackColorTarget();
                const uint32_t lit512 = countLitPixels(px512);
                if (!check(drainsAfter == drainsBefore,
                           "M20-C2.1 512K RenderScene executes compute->indirect draw with ZERO CPU queue drains") ||
                    !check(renderer.InspectVFXGpuPoolCountersForTest(poolKey512, rb512) && rb512.Valid &&
                               rb512.AliveCount == 512000u && rb512.IndirectInstanceNum == 512000u &&
                               (rb512.AliveCount + rb512.FreeCount == rb512.Capacity),
                           "M20-C2.1 512K additive GPU simulation reports Alive=512000 & IndirectInstanceNum=512000") ||
                    !check(lit512 > 100u,
                           "M20-C2.1 512K additive GPU particles render visible pixels via RecordDrawIndexedIndirect")) {
                    return false;
                }
                stressScene->OnRuntimeStop(nullptr);
            }

            // 3. Mixed CPU->GPU Bridge (SubEmitterTrigger::Collision spawns GPU child on exact collision frame) + Route Fallbacks
            {
                auto mixScene = std::make_shared<Scene>();
                auto ent = mixScene->CreateEntity("MixedCollisionBridge");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C21_MixedBridge");

                auto& parentEd = comp.InlineDefinition.Emitters[0];
                parentEd.Id = "CpuCollisionParent";
                parentEd.Name = "CpuCollisionParent";
                parentEd.RequestedRoute = VFXExecutionRoute::CPU;
                parentEd.Config.EmissionRate = 0.0f;
                parentEd.Config.Lifetime = {2.0f, 2.0f};
                parentEd.Config.StartSize = {0.1f, 0.1f};
                parentEd.Config.EndSize = {0.1f, 0.1f};
                parentEd.Config.Collision.Enabled = true;
                parentEd.Config.Collision.CollisionMode = ParticleCollisionMode::Floor;
                parentEd.Config.Collision.FloorHeight = 0.0f;
                parentEd.Config.Collision.FloorKill = true;
                parentEd.Config.Modules.SubEmitters = true;
                parentEd.Config.SubEmitters.clear();
                parentEd.Config.SubEmitters.push_back(
                    SubEmitterConfig(SubEmitterTrigger::Collision, "GpuChildBurst", 6u, 1.0f, false, false, 0.0f));

                EmitterDefinition childEd = CreateDefaultParticleEffect("ChildTmp").Emitters[0];
                childEd.Id = "GpuChildBurst";
                childEd.Name = "GpuChildBurst";
                childEd.TriggerOnly = true;
                childEd.RequestedRoute = VFXExecutionRoute::GPU;
                childEd.OutputKind = VFXOutputKind::Billboard;
                childEd.Config.MaxParticles = 128u;
                childEd.Config.EmissionRate = 0.0f;
                childEd.Config.Lifetime = {1.5f, 1.5f};
                childEd.Config.StartSize = {1.2f, 1.2f};
                childEd.Config.EndSize = {1.2f, 1.2f};
                childEd.Config.InitialSpeed = {0.0f, 0.0f};
                childEd.Config.GravityModifier = 0.0f;
                childEd.Config.BlendMode = ParticleBlendMode::Additive;
                childEd.Config.StartColor = {0.1f, 1.0f, 0.15f, 1.0f};
                childEd.Config.ColorOverLifetime.SetSimple({0.1f, 1.0f, 0.15f, 1.0f}, {0.1f, 1.0f, 0.15f, 1.0f});
                childEd.Config.Modules.Size = true;
                childEd.Config.Modules.Color = true;
                comp.InlineDefinition.Emitters.push_back(childEd);

                // Unsupported GPU route fallbacks (Ribbon + ScenePhysics)
                auto fbEnt = mixScene->CreateEntity("UnsupportedGpuFallback");
                auto& fbComp = fbEnt.AddComponent<VFXComponent>();
                fbComp.InlineDefinition = CreateDefaultParticleEffect("M20C21_RibbonFallback");
                fbComp.InlineDefinition.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
                fbComp.InlineDefinition.Emitters[0].OutputKind = VFXOutputKind::Ribbon;

                mixScene->OnRuntimeStart(nullptr);
                auto* mixInst = mixScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                const auto fbTel = mixScene->GetVFXSystem().GetInstanceTelemetry(fbComp.RuntimeHandle);
                if (!check(mixInst && mixInst->Emitters.size() == 2 &&
                               mixInst->Emitters[0].ResolvedRoute == VFXExecutionRoute::CPU &&
                               mixInst->Emitters[1].ResolvedRoute == VFXExecutionRoute::GPU,
                           "M20-C2.1 Mixed effect resolves parent CPU + child GPU routes") ||
                    !check(fbTel.EffectiveRoute == VFXExecutionRoute::CPU && !fbTel.FallbackOrFailureReason.empty(),
                           "M20-C2.1 Explicit GPU Ribbon falls back to CPU with non-empty diagnostic")) {
                    return false;
                }

                // Spawn 1 parent particle guaranteed to cross FloorHeight=0.0f during this single 1/60s tick
                ParticleSpawnData fallSp;
                fallSp.ParticleUID = 9001u;
                fallSp.Position = {0.0f, 0.08f, 0.0f};
                fallSp.Velocity = {0.0f, -20.0f, 0.0f};
                fallSp.Lifetime = 2.0f;
                fallSp.StartSize = 0.1f;
                fallSp.EndSize = 0.1f;
                mixInst->Emitters[0].System->GetPool().Spawn(fallSp);

                mixScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                if (!check(mixInst->Emitters[1].GpuBridgePositionsAndScales.size() == 6u,
                           "M20-C2.1 CPU collision event bridges 6 child spawns onto GPU bridge queue on collision frame")) {
                    return false;
                }

                renderer.RenderScene(mixScene, camera, renderTarget, renderDepth, gpuSettings);
                VFXGpuPoolCountersReadback rbBridge{};
                const auto pxBridge = readbackColorTarget();
                const uint32_t litGreen = countLitPixels(pxBridge);
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(mixInst->Emitters[1].GpuPoolKey, rbBridge) &&
                               rbBridge.Valid && rbBridge.AliveCount == 6u && rbBridge.IndirectInstanceNum == 6u &&
                               (rbBridge.AliveCount + rbBridge.FreeCount == rbBridge.Capacity),
                           "M20-C2.1 GPU child burst simulates all 6 bridged particles on the exact collision frame") ||
                    !check(litGreen > 20u,
                           "M20-C2.1 Bridged GPU child burst renders visible pixels on exact collision frame")) {
                    return false;
                }
                mixScene->OnRuntimeStop(nullptr);
            }

            // 4. M20-C2.2 Per-View Back-to-Front GPU Bitonic Sort (512 & 128K), Multi-Camera Isolation, Async Telemetry, Resize & Rewind
            {
                // 4a. 128K (131,072) Monotonic GPU Back-to-Front Bitonic Sort Parity
                auto sortScene = std::make_shared<Scene>();
                auto ent = sortScene->CreateEntity("Gpu128kSortedAlpha");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C22_128KSort");
                auto& ed = comp.InlineDefinition.Emitters[0];
                ed.RequestedRoute = VFXExecutionRoute::GPU;
                ed.OutputKind = VFXOutputKind::Billboard;
                ed.Config.MaxParticles = 131072u;
                ed.Config.EmissionRate = 0.0f;
                ed.Config.Lifetime = {2.0f, 2.0f};
                ed.Config.StartSize = {0.15f, 0.15f};
                ed.Config.EndSize = {0.15f, 0.15f};
                ed.Config.InitialSpeed = {0.0f, 0.0f};
                ed.Config.GravityModifier = 0.0f;
                ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                ed.Config.Shape.Type = ParticleEmitterShapeType::Box;
                ed.Config.Shape.BoxExtents = {1.5f, 1.5f, 8.0f};
                ed.Config.StartColor = {0.2f, 0.7f, 1.0f, 0.5f};
                ed.Config.ColorOverLifetime.SetSimple({0.2f, 0.7f, 1.0f, 0.5f}, {0.2f, 0.7f, 1.0f, 0.5f});
                ed.Config.Modules.Shape = true;
                ed.Config.Modules.Size = true;
                ed.Config.Modules.Color = true;

                sortScene->OnRuntimeStart(nullptr);
                sortScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 131072u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                sortScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);

                renderer.RenderScene(sortScene, camera, renderTarget, renderDepth, gpuSettings);
                auto* sInst = sortScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                const uint64_t sortPoolKey = sInst->Emitters[0].GpuPoolKey;
                const uint64_t sortViewKey = renderer.GetLastProductVFXViewKey();
                VFXGpuViewSortReadback sort128RB{};
                if (!check(renderer.InspectVFXViewSortForTest(sortViewKey, sortPoolKey, sort128RB) &&
                               sort128RB.Valid && sort128RB.SortCapacity == 131072u &&
                               sort128RB.VisibleCount > 100000u &&
                               sort128RB.IndirectInstanceNum == sort128RB.VisibleCount,
                           "M20-C2.2 128K GPU view sort produces valid culled visible count and indirect args")) {
                    return false;
                }
                bool monotonic = true;
                bool sentinelsOk = true;
                for (uint32_t i = 0u; i + 1u < sort128RB.VisibleCount; ++i) {
                    if (sort128RB.SortKeys[i] > sort128RB.SortKeys[i + 1u]) {
                        monotonic = false;
                        break;
                    }
                }
                for (uint32_t i = sort128RB.VisibleCount; i < sort128RB.SortCapacity; ++i) {
                    if (sort128RB.SortKeys[i] != 0xFFFFFFFFu) {
                        sentinelsOk = false;
                        break;
                    }
                }
                if (!check(monotonic && sentinelsOk,
                           "M20-C2.2 128K GPU bitonic sort preserves monotonic back-to-front ordering and 0xFFFFFFFF sentinel tail")) {
                    return false;
                }
                sortScene->OnRuntimeStop(nullptr);
            }

            {
                // 4b. Simultaneous Multi-Camera Isolation (Main +Z, CameraPiP -Z, SecondaryCamera Preview +Z) + Overlap Visual Order
                auto multiScene = std::make_shared<Scene>();
                auto ent = multiScene->CreateEntity("MultiViewSortedAlpha");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C22_MultiView");
                auto& ed = comp.InlineDefinition.Emitters[0];
                ed.RequestedRoute = VFXExecutionRoute::GPU;
                ed.OutputKind = VFXOutputKind::Billboard;
                ed.Config.MaxParticles = 512u;
                ed.Config.EmissionRate = 0.0f;
                ed.Config.Lifetime = {4.0f, 4.0f};
                ed.Config.StartSize = {1.0f, 1.0f};
                ed.Config.EndSize = {1.0f, 1.0f};
                ed.Config.InitialSpeed = {0.0f, 0.0f};
                ed.Config.GravityModifier = 0.0f;
                ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                ed.Config.StartColor = {1.0f, 1.0f, 1.0f, 1.0f};
                ed.Config.ColorOverLifetime.SetSimple({1.0f, 1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f});
                ed.Config.Modules.Size = true;
                ed.Config.Modules.Color = true;
                ed.Config.Modules.Alpha = true;

                multiScene->OnRuntimeStart(nullptr);
                auto* mInst = multiScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                const uint64_t multiPoolKey = mInst->Emitters[0].GpuPoolKey;
                auto& stk = mInst->Emitters[0];
                uint32_t salt1 = 101u, salt2 = 202u;
                float fSalt1 = 0.0f, fSalt2 = 0.0f;
                std::memcpy(&fSalt1, &salt1, 4);
                std::memcpy(&fSalt2, &salt2, 4);
                // Particle 0 at Z=+2 (RED, near to +Z camera), Particle 1 at Z=-2 (BLUE, near to -Z camera)
                stk.GpuBridgePositionsAndScales.push_back({0.0f, 0.0f, 2.0f, 3.5f});
                stk.GpuBridgeVelocitiesAndSalts.push_back({0.0f, 0.0f, 0.0f, fSalt1});
                stk.GpuBridgeColors.push_back({1.0f, 0.05f, 0.05f, 0.85f});
                stk.GpuBridgePositionsAndScales.push_back({0.0f, 0.0f, -2.0f, 3.5f});
                stk.GpuBridgeVelocitiesAndSalts.push_back({0.0f, 0.0f, 0.0f, fSalt2});
                stk.GpuBridgeColors.push_back({0.05f, 0.05f, 1.0f, 0.85f});

                multiScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                RenderWorld multiWorld = ExtractRenderWorld(*multiScene);
                (void)ResolveRenderWorldResources(multiWorld);

                RHITexture pipColor, previewColor;
                if (!check(pipColor.Init(RHITextureDesc::RenderTarget2D(resolution, resolution)) &&
                               previewColor.Init(RHITextureDesc::RenderTarget2D(resolution, resolution)),
                           "M20-C2.2 Init multi-camera color targets")) {
                    return false;
                }

                PerspectiveCamera mainCam = camera;
                mainCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                      glm::vec3(0.0f, 0.0f, 6.0f));
                PerspectiveCamera pipCam = camera;
                pipCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, -6.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                     glm::vec3(0.0f, 0.0f, -6.0f));
                PerspectiveCamera previewCam = mainCam;

                device.WaitIdle();
                // Render Main, PiP, SecondaryCamera Preview back-to-back with ZERO WaitIdle between views!
                renderer.RenderWorldView(multiWorld, mainCam, renderTarget, renderDepth, gpuSettings,
                                         nullptr, {}, false, RenderViewKind::Main);
                const uint64_t mainViewKey = renderer.GetLastProductVFXViewKey();
                renderer.RenderWorldView(multiWorld, pipCam, &pipColor, renderDepth, gpuSettings,
                                         nullptr, {}, false, RenderViewKind::CameraPiP);
                const uint64_t pipViewKey = renderer.GetLastProductVFXViewKey();
                renderer.RenderWorldView(multiWorld, previewCam, &previewColor, renderDepth, gpuSettings,
                                         nullptr, {}, false, RenderViewKind::SecondaryCamera);
                const uint64_t previewViewKey = renderer.GetLastProductVFXViewKey();

                if (!check(mainViewKey != pipViewKey && pipViewKey != previewViewKey && mainViewKey != previewViewKey,
                           "M20-C2.2 Distinct VFX view keys generated across Main, CameraPiP, SecondaryCamera")) {
                    return false;
                }

                VFXGpuViewSortReadback rbMain{}, rbPip{}, rbPrev{};
                if (!check(renderer.InspectVFXViewSortForTest(mainViewKey, multiPoolKey, rbMain) &&
                               renderer.InspectVFXViewSortForTest(pipViewKey, multiPoolKey, rbPip) &&
                               renderer.InspectVFXViewSortForTest(previewViewKey, multiPoolKey, rbPrev) &&
                               rbMain.Valid && rbPip.Valid && rbPrev.Valid &&
                               rbMain.VisibleCount == 2u && rbPip.VisibleCount == 2u && rbPrev.VisibleCount == 2u &&
                               rbMain.SortedIndices[0] != rbPip.SortedIndices[0] &&
                               rbMain.SortedIndices[0] == rbPrev.SortedIndices[0],
                           "M20-C2.2 Simultaneous Main, PiP, and Preview views maintain independent isolated sort orders without clobbering")) {
                    return false;
                }

                auto readTargetPixels = [&](RHITexture* tgt) {
                    const auto lay = GetVFXReadbackLayout(resolution, resolution, false);
                    std::vector<uint8_t> px;
                    if (!copy.Reset() || !copy.Begin()) return px;
                    copy.TransitionTexture(tgt->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                    nri::TextureDataLayoutDesc tl{};
                    tl.rowPitch = lay.RowPitch;
                    tl.slicePitch = lay.SlicePitch;
                    nri::TextureRegionDesc tr{};
                    tr.width = resolution;
                    tr.height = resolution;
                    tr.depth = 1;
                    copy.ReadbackTextureToBuffer(*readback.GetNative(), tl, *tgt->GetNative(), tr);
                    copy.TransitionTexture(tgt->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                    if (!copy.End() || !copy.Submit()) return px;
                    device.WaitIdle();
                    if (const auto* mapped = static_cast<const uint8_t*>(readback.Map())) {
                        px.resize(resolution * resolution * 4);
                        for (uint32_t y = 0; y < resolution; ++y) {
                            std::memcpy(px.data() + y * resolution * 4, mapped + y * lay.RowPitch, resolution * 4);
                        }
                        readback.Unmap();
                    }
                    return px;
                };
                auto sumRGB = [&](const std::vector<uint8_t>& px, uint64_t& outR, uint64_t& outB) {
                    outR = 0; outB = 0;
                    for (size_t i = 0; i + 3 < px.size(); i += 4) {
                        outR += px[i];
                        outB += px[i + 2];
                    }
                };
                uint64_t rMain = 0, bMain = 0, rPip = 0, bPip = 0, rPrev = 0, bPrev = 0;
                sumRGB(readTargetPixels(renderTarget), rMain, bMain);
                sumRGB(readTargetPixels(&pipColor), rPip, bPip);
                sumRGB(readTargetPixels(&previewColor), rPrev, bPrev);
                if (!check(rMain > bMain * 2 && bPip > rPip * 2 && rPrev > bPrev * 2,
                           "M20-C2.2 Multi-view visual alpha compositing: Main & Preview RED-over-BLUE, PiP BLUE-over-RED")) {
                    return false;
                }
                pipColor.Shutdown();
                previewColor.Shutdown();
                multiScene->OnRuntimeStop(nullptr);
            }

            {
                // 4c. 3-Slot Async Telemetry Parity + Resize + Preview Rewind (zero queue drains inside RenderScene)
                auto telScene = std::make_shared<Scene>();
                auto ent = telScene->CreateEntity("AsyncTelResizeRewind");
                auto& comp = ent.AddComponent<VFXComponent>();
                comp.InlineDefinition = CreateDefaultParticleEffect("M20C22_Telemetry");
                auto& ed = comp.InlineDefinition.Emitters[0];
                ed.RequestedRoute = VFXExecutionRoute::GPU;
                ed.OutputKind = VFXOutputKind::Billboard;
                ed.Config.MaxParticles = 4096u;
                ed.Config.EmissionRate = 0.0f;
                ed.Config.Lifetime = {4.0f, 4.0f};
                ed.Config.StartSize = {0.4f, 0.4f};
                ed.Config.EndSize = {0.4f, 0.4f};
                ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                ed.Config.Modules.Size = true;
                ed.Config.Modules.Color = true;

                telScene->OnRuntimeStart(nullptr);
                device.WaitIdle();
                telScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 2048u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));

                const uint64_t drainsBefore = device.GetQueueDrainCount();
                for (int frame = 0; frame < 4; ++frame) {
                    telScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                    renderer.RenderScene(telScene, camera, renderTarget, renderDepth, gpuSettings);
                }
                const uint64_t drainsAfter = device.GetQueueDrainCount();

                const auto& sceneTel = telScene->GetVFXSystem().GetTelemetry();
                const auto instTel = telScene->GetVFXSystem().GetInstanceTelemetry(comp.RuntimeHandle);
                if (!check(drainsAfter == drainsBefore,
                           "M20-C2.2 3-slot async telemetry harvests completed counters with ZERO synchronous queue drains") ||
                    !check(sceneTel.EffectiveRoute == VFXExecutionRoute::GPU &&
                               sceneTel.GpuPoolBytes > 0u && sceneTel.AliveParticles >= 2048u &&
                               instTel.GpuPoolBytes > 0u && instTel.AliveParticles == 2048u,
                           "M20-C2.2 Async telemetry reports accurate GPU AliveParticles and GpuPoolBytes")) {
                    return false;
                }

                // Viewport resize survival under sorted GPU indirect rendering
                RHITexture rColor, rDepth;
                if (!check(rColor.Init(RHITextureDesc::RenderTarget2D(256u, 192u)) &&
                               rDepth.Init(RHITextureDesc::DepthStencil2D(256u, 192u)),
                           "M20-C2.2 Init resized targets")) {
                    return false;
                }
                camera.SetPerspective(60.0f, 256.0f / 192.0f, 0.1f, 300.0f);
                telScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(telScene, camera, &rColor, &rDepth, gpuSettings);
                camera.SetPerspective(60.0f, 1.0f, 0.1f, 300.0f);
                device.WaitIdle();
                rColor.Shutdown();
                rDepth.Shutdown();

                // Preview rewind / Restart resets GPU pool cleanly
                telScene->GetVFXSystem().Restart(comp.RuntimeHandle, nullptr);
                telScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(telScene, camera, renderTarget, renderDepth, gpuSettings);
                auto* rInst = telScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
                VFXGpuPoolCountersReadback rbRewind{};
                if (!check(renderer.InspectVFXGpuPoolCountersForTest(rInst->Emitters[0].GpuPoolKey, rbRewind) &&
                               rbRewind.Valid && rbRewind.AliveCount == 0u &&
                               rbRewind.FreeCount == 4096u && rbRewind.IndirectInstanceNum == 0u,
                           "M20-C2.2 Preview rewind/Restart cleanly resets GPU pool and indirect draw count to 0")) {
                    return false;
                }
                telScene->OnRuntimeStop(nullptr);
            }

            // 5. M20-C3.1 Hybrid Async DXC Compiler: Stack vs Custom Graph GPU Parity, Out-of-Order/Epoch Discard,
            //    Valid->Invalid->Valid Zero-Blanking Retention, Cancel-on-Close & Prewarm Keys
            {
                const RHIShaderFormat shaderFmt = (device.GetBackend() == RHIType::Vulkan)
                    ? RHIShaderFormat::SPIRV
                    : RHIShaderFormat::DXIL;
                const RHI::RHIPipelineLayout* simLayout = renderer.GetVFXSimulationPipelineLayout();
                const uint64_t activeEpoch = device.GetEpoch();
                if (!check(simLayout != nullptr, "M20-C3.1 RHISceneRenderer exposes VFXSimulation pipeline layout")) {
                    return false;
                }

                VFXCompileQueue compileQueue;
                VFXGenerationStore genStore;
                const uint64_t customAssetUUID = 0xC31000001234ull;
                const uint64_t studioSessionId = 4242ull;

                auto makeCustomBaseEffect = [](const std::string& name, glm::vec4 overrideColor) {
                    ParticleEffectDefinition def = CreateDefaultParticleEffect(name);
                    def.ExposedParameters.push_back({
                        "GraphTint",
                        "Graph Tint",
                        VFXValueType::Color,
                        VFXTypedValue::FromColor(overrideColor),
                        false, 0.0f, 1.0f, ""
                    });
                    auto& ed = def.Emitters[0];
                    ed.RequestedRoute = VFXExecutionRoute::GPU;
                    ed.OutputKind = VFXOutputKind::Billboard;
                    ed.Config.MaxParticles = 128u;
                    ed.Config.EmissionRate = 0.0f;
                    ed.Config.Lifetime = {2.0f, 2.0f};
                    ed.Config.StartSize = {0.8f, 0.8f};
                    ed.Config.EndSize = {0.8f, 0.8f};
                    ed.Config.InitialSpeed = {0.0f, 0.0f};
                    ed.Config.GravityModifier = 0.0f;
                    ed.Config.BlendMode = ParticleBlendMode::Additive;
                    ed.Config.StartColor = {1.0f, 0.05f, 0.05f, 1.0f};
                    ed.Config.ColorOverLifetime.SetSimple({1.0f, 0.05f, 0.05f, 1.0f}, {1.0f, 0.05f, 0.05f, 1.0f});
                    ed.Config.Modules.Size = true;
                    ed.Config.Modules.Color = true;
                    ed.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
                    return def;
                };

                // 5a. Stack vs Custom-Graph GPU Equivalence (zero extra accel offset vs Stack)
                ParticleEffectDefinition stackDef = makeCustomBaseEffect("M20C31_StackEquiv", {1, 1, 1, 1});
                stackDef.Emitters[0].VisualGraph.Enabled = false;

                ParticleEffectDefinition graphEquivDef = makeCustomBaseEffect("M20C31_GraphEquiv", {1, 1, 1, 1});
                {
                    auto& vg = graphEquivDef.Emitters[0].VisualGraph;
                    VFXGraphNode nZero;
                    nZero.NodeId = "zero_acc";
                    nZero.Kind = VFXGraphNodeKind::Constant;
                    nZero.Stage = VFXGraphStage::Update;
                    nZero.ConstantValue = VFXTypedValue::FromVec3({0.0f, 0.0f, 0.0f});
                    nZero.EditorPosition = {100.0f, 100.0f};
                    vg.Nodes.push_back(nZero);
                    vg.Links.push_back({"l_equiv", "zero_acc", "value", "ctx_update", "accelOffset"});
                }

                VFXCompileRequest reqEquiv{};
                reqEquiv.AssetUUID = customAssetUUID;
                reqEquiv.SemanticRevision = 1u;
                reqEquiv.DeviceEpoch = activeEpoch;
                reqEquiv.SessionID = studioSessionId;
                reqEquiv.EmitterId = graphEquivDef.Emitters[0].Id;
                reqEquiv.Target = {shaderFmt, device.GetBackend(), true};
                reqEquiv.EffectSnapshot = graphEquivDef;
                compileQueue.Enqueue(reqEquiv);
                compileQueue.WaitForIdle();

                std::vector<VFXCompileResult> results;
                if (!check(compileQueue.PollCompleted(results) && results.size() == 1u &&
                               results[0].Success && results[0].UsesCustomShader &&
                               genStore.AcceptResult(results[0], activeEpoch, simLayout, &compileQueue),
                           "M20-C3.1 Async DXC compiles custom graph shader cleanly on background worker & finalizes PSO on RHI thread")) {
                    return false;
                }
                auto equivGen = genStore.GetActiveGeneration(customAssetUUID, graphEquivDef.Emitters[0].Id);
                renderer.RegisterVFXCustomGeneration(equivGen->StructuralHash, equivGen);

                auto runSingleBurstCheck = [&](const ParticleEffectDefinition& def, uint32_t& outLitPixels, uint64_t& outPoolKey) {
                    auto sc = std::make_shared<Scene>();
                    auto e = sc->CreateEntity("EquivEnt");
                    auto& c = e.AddComponent<VFXComponent>();
                    c.InlineDefinition = def;
                    sc->OnRuntimeStart(nullptr);
                    sc->GetVFXSystem().EmitBurst(c.RuntimeHandle, 64u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                    sc->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                    renderer.RenderScene(sc, camera, renderTarget, renderDepth, gpuSettings);
                    auto* ins = sc->GetVFXSystem().GetInstance(c.RuntimeHandle);
                    outPoolKey = ins->Emitters[0].GpuPoolKey;
                    VFXGpuPoolCountersReadback rb{};
                    const bool ok = renderer.InspectVFXGpuPoolCountersForTest(outPoolKey, rb) &&
                                    rb.Valid && rb.AliveCount == 64u && rb.IndirectInstanceNum == 64u;
                    outLitPixels = countLitPixels(readbackColorTarget());
                    sc->OnRuntimeStop(nullptr);
                    return ok;
                };
                uint32_t litStack = 0u, litGraph = 0u;
                uint64_t pkStack = 0ull, pkGraph = 0ull;
                if (!check(runSingleBurstCheck(stackDef, litStack, pkStack) &&
                               runSingleBurstCheck(graphEquivDef, litGraph, pkGraph) &&
                               litStack > 20u &&
                               std::abs(static_cast<int>(litStack) - static_cast<int>(litGraph)) <= 4,
                           "M20-C3.1 Stack vs Custom-Graph GPU simulation & pixel output parity confirmed")) {
                    return false;
                }

                // 5b. Live Custom Math Shader (Green color override + size scale) + Cache Hit on Layout-Only Move
                ParticleEffectDefinition customGreenDef = makeCustomBaseEffect("M20C31_CustomGreen", {0.0f, 1.0f, 0.0f, 1.0f});
                {
                    auto& vg = customGreenDef.Emitters[0].VisualGraph;
                    VFXGraphNode nParam;
                    nParam.NodeId = "p_tint";
                    nParam.Kind = VFXGraphNodeKind::ExposedParam;
                    nParam.Stage = VFXGraphStage::Initialize;
                    nParam.ParamId = "GraphTint";
                    nParam.EditorPosition = {20.0f, 40.0f};
                    VFXGraphNode nScale;
                    nScale.NodeId = "c_scale";
                    nScale.Kind = VFXGraphNodeKind::Constant;
                    nScale.Stage = VFXGraphStage::Update;
                    nScale.ConstantValue = VFXTypedValue::FromFloat(1.5f);
                    nScale.EditorPosition = {20.0f, 140.0f};
                    vg.Nodes.push_back(nParam);
                    vg.Nodes.push_back(nScale);
                    vg.Links.push_back({"l_col", "p_tint", "value", "ctx_init", "colorOverride"});
                    vg.Links.push_back({"l_sz", "c_scale", "value", "ctx_update", "sizeScale"});
                }

                VFXCompileRequest reqGreen{};
                reqGreen.AssetUUID = customAssetUUID;
                reqGreen.SemanticRevision = 10u;
                reqGreen.DeviceEpoch = activeEpoch;
                reqGreen.SessionID = studioSessionId;
                reqGreen.EmitterId = customGreenDef.Emitters[0].Id;
                reqGreen.Target = {shaderFmt, device.GetBackend(), true};
                reqGreen.EffectSnapshot = customGreenDef;
                compileQueue.Enqueue(reqGreen);
                compileQueue.WaitForIdle();
                if (!check(compileQueue.PollCompleted(results) && results.size() == 1u &&
                               genStore.AcceptResult(results[0], activeEpoch, simLayout, &compileQueue),
                           "M20-C3.1 Custom Green math graph compiled & accepted at rev 10")) {
                    return false;
                }
                auto greenGen = genStore.GetActiveGeneration(customAssetUUID, customGreenDef.Emitters[0].Id);
                renderer.RegisterVFXCustomGeneration(greenGen->StructuralHash, greenGen);

                // Layout-only EditorPosition move triggers ZERO new DXC compiles (CacheHit)
                const uint64_t compilesBeforeLayout = compileQueue.ShaderCompileCount();
                const uint64_t cacheHitsBeforeLayout = compileQueue.ShaderCacheHitCount();
                ParticleEffectDefinition movedLayoutDef = customGreenDef;
                for (auto& n : movedLayoutDef.Emitters[0].VisualGraph.Nodes) {
                    n.EditorPosition += glm::vec2(180.0f, 95.0f);
                }
                VFXCompileRequest reqLayoutMove = reqGreen;
                reqLayoutMove.SemanticRevision = 11u;
                reqLayoutMove.EffectSnapshot = movedLayoutDef;
                compileQueue.Enqueue(reqLayoutMove);
                compileQueue.WaitForIdle();
                if (!check(compileQueue.PollCompleted(results) && results.size() == 1u && results[0].CacheHit &&
                               genStore.AcceptResult(results[0], activeEpoch, simLayout, &compileQueue) &&
                               compileQueue.ShaderCompileCount() == compilesBeforeLayout &&
                               compileQueue.ShaderCacheHitCount() == cacheHitsBeforeLayout + 1u,
                           "M20-C3.1 Layout-only EditorPosition edit hits bytecode cache with 0 DXC invocations")) {
                    return false;
                }

                // Verify live green GPU pixels executed by custom shader
                {
                    auto gScene = std::make_shared<Scene>();
                    auto ge = gScene->CreateEntity("CustomGreenEnt");
                    auto& gc = ge.AddComponent<VFXComponent>();
                    gc.InlineDefinition = customGreenDef;
                    gScene->OnRuntimeStart(nullptr);
                    gScene->GetVFXSystem().EmitBurst(gc.RuntimeHandle, 32u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                    gScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                    renderer.RenderScene(gScene, camera, renderTarget, renderDepth, gpuSettings);
                    const auto pxG = readbackColorTarget();
                    uint64_t sumR = 0, sumG = 0, sumB = 0;
                    for (size_t i = 0; i + 3 < pxG.size(); i += 4) {
                        sumR += pxG[i];
                        sumG += pxG[i + 1];
                        sumB += pxG[i + 2];
                    }
                    if (!check(sumG > 500ull && sumG > sumR * 3ull && sumG > sumB * 2ull,
                               "M20-C3.1 Custom graph ExposedParam colorOverride & sizeScale produce live green GPU pixels")) {
                        std::printf("  [VFX GPU] Debug RGB sums: R=%llu G=%llu B=%llu\n",
                                    static_cast<unsigned long long>(sumR),
                                    static_cast<unsigned long long>(sumG),
                                    static_cast<unsigned long long>(sumB));
                        return false;
                    }
                    gScene->OnRuntimeStop(nullptr);
                }

                // 5c. Out-of-order / stale SemanticRevision & stale DeviceEpoch discard
                {
                    VFXCompileResult staleRevRes = results[0];
                    staleRevRes.SemanticRevision = 9u; // older than rev 11
                    VFXCompileResult staleEpochRes = results[0];
                    staleEpochRes.SemanticRevision = 12u;
                    staleEpochRes.DeviceEpoch = activeEpoch + 99u; // mismatched epoch

                    const bool revRejected = !genStore.AcceptResult(staleRevRes, activeEpoch, simLayout, &compileQueue);
                    const bool epochRejected = !genStore.AcceptResult(staleEpochRes, activeEpoch, simLayout, &compileQueue);

                    // Queue coalescing/superseding test (delayed rev 12 superseded immediately by rev 13)
                    VFXCompileRequest rSlow = reqGreen;
                    rSlow.SemanticRevision = 12u;
                    rSlow.ArtificialDelayMsForTest = 60u;
                    VFXCompileRequest rFast = reqGreen;
                    rFast.SemanticRevision = 13u;
                    const uint64_t staleBefore = compileQueue.DiscardedStaleCount();
                    compileQueue.Enqueue(rSlow);
                    compileQueue.Enqueue(rFast);
                    compileQueue.WaitForIdle();
                    std::vector<VFXCompileResult> supersedeRes;
                    const bool gotOne = compileQueue.PollCompleted(supersedeRes) &&
                                        supersedeRes.size() == 1u &&
                                        supersedeRes[0].SemanticRevision == 13u &&
                                        genStore.AcceptResult(supersedeRes[0], activeEpoch, simLayout, &compileQueue);

                    if (!check(revRejected && genStore.OutOfOrderDiscardCount() > 0u &&
                               epochRejected && genStore.StaleEpochDiscardCount() > 0u &&
                               gotOne && compileQueue.DiscardedStaleCount() > staleBefore,
                           "M20-C3.1 Out-of-order stale revisions, stale DeviceEpoch & superseded compile jobs discarded cleanly")) {
                        return false;
                    }
                }

                // 5d. Valid -> Invalid -> Valid Zero-Blanking Generation Retention
                {
                    const auto retainedGenBefore = genStore.GetActiveGeneration(customAssetUUID, customGreenDef.Emitters[0].Id);
                    ParticleEffectDefinition invalidDef = customGreenDef;
                    // Introduce a pin type mismatch error at rev 14
                    invalidDef.Emitters[0].VisualGraph.Links[1] = {"l_bad", "c_scale", "value", "ctx_update", "accelOffset"};
                    VFXCompileRequest reqInvalid = reqGreen;
                    reqInvalid.SemanticRevision = 14u;
                    reqInvalid.EffectSnapshot = invalidDef;
                    compileQueue.Enqueue(reqInvalid);
                    compileQueue.WaitForIdle();

                    std::vector<VFXCompileResult> invRes;
                    const bool polledInv = compileQueue.PollCompleted(invRes) && invRes.size() == 1u;
                    const bool acceptedInv = polledInv && genStore.AcceptResult(invRes[0], activeEpoch, simLayout, &compileQueue);
                    const auto retainedAfterInvalid = genStore.GetActiveGeneration(customAssetUUID, customGreenDef.Emitters[0].Id);
                    const auto& diagsAfterInvalid = genStore.GetLatestDiagnostics(customAssetUUID, customGreenDef.Emitters[0].Id);

                    if (!check(polledInv && !acceptedInv &&
                               !diagsAfterInvalid.empty() && diagsAfterInvalid[0].Code == "VFX_GRAPH_TYPE_MISMATCH" &&
                               retainedAfterInvalid != nullptr &&
                               retainedAfterInvalid.get() == retainedGenBefore.get(),
                           "M20-C3.1 Invalid graph edit records diagnostic while preserving prior valid VFXReadyGeneration (zero blanking)")) {
                        return false;
                    }

                    // Render with retained valid generation during invalid authoring edit (still draws green particles!)
                    {
                        auto rScene = std::make_shared<Scene>();
                        auto re = rScene->CreateEntity("RetainedGenEnt");
                        auto& rc = re.AddComponent<VFXComponent>();
                        rc.InlineDefinition = customGreenDef;
                        rScene->OnRuntimeStart(nullptr);
                        rScene->GetVFXSystem().EmitBurst(rc.RuntimeHandle, 32u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
                        rScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                        renderer.RenderScene(rScene, camera, renderTarget, renderDepth, gpuSettings);
                        const uint32_t litDuringInvalid = countLitPixels(readbackColorTarget());
                        rScene->OnRuntimeStop(nullptr);
                        if (!check(litDuringInvalid > 20u,
                                   "M20-C3.1 Scene continues rendering retained generation particles with zero blanking across invalid edit")) {
                            return false;
                        }
                    }

                    // Recover cleanly on rev 15 with a new valid color (Red)
                    ParticleEffectDefinition validRecoverDef = makeCustomBaseEffect("M20C31_RecoverRed", {1.0f, 0.05f, 0.05f, 1.0f});
                    validRecoverDef.Emitters[0].Id = customGreenDef.Emitters[0].Id;
                    {
                        auto& vg = validRecoverDef.Emitters[0].VisualGraph;
                        VFXGraphNode nParam;
                        nParam.NodeId = "p_tint_red";
                        nParam.Kind = VFXGraphNodeKind::ExposedParam;
                        nParam.Stage = VFXGraphStage::Initialize;
                        nParam.ParamId = "GraphTint";
                        vg.Nodes.push_back(nParam);
                        vg.Links.push_back({"l_red", "p_tint_red", "value", "ctx_init", "colorOverride"});
                    }
                    VFXCompileRequest reqValid15 = reqGreen;
                    reqValid15.SemanticRevision = 15u;
                    reqValid15.EffectSnapshot = validRecoverDef;
                    compileQueue.Enqueue(reqValid15);
                    compileQueue.WaitForIdle();

                    std::vector<VFXCompileResult> recRes;
                    if (!check(compileQueue.PollCompleted(recRes) && recRes.size() == 1u &&
                                   genStore.AcceptResult(recRes[0], activeEpoch, simLayout, &compileQueue),
                               "M20-C3.1 Valid edit rev 15 compiles and upgrades VFXReadyGeneration cleanly")) {
                        return false;
                    }
                    const auto upgradedGen = genStore.GetActiveGeneration(customAssetUUID, validRecoverDef.Emitters[0].Id);
                    if (!check(upgradedGen != nullptr && upgradedGen->SemanticRevision == 15u &&
                                   genStore.GetLatestDiagnostics(customAssetUUID, validRecoverDef.Emitters[0].Id).empty(),
                               "M20-C3.1 Valid->Invalid->Valid transitions upgrade cleanly with 0 diagnostics")) {
                        return false;
                    }
                    renderer.RegisterVFXCustomGeneration(upgradedGen->StructuralHash, upgradedGen);
                    renderer.UnregisterVFXCustomGeneration(upgradedGen->StructuralHash);
                }

                // 5e. Cancel-on-Close cancels active/pending preview session compiles
                {
                    VFXCompileRequest reqCancel = reqGreen;
                    reqCancel.SessionID = 777ull;
                    reqCancel.AssetUUID = customAssetUUID + 1ull;
                    reqCancel.SemanticRevision = 1u;
                    reqCancel.ArtificialDelayMsForTest = 80u;
                    const uint64_t discBefore = compileQueue.DiscardedStaleCount();
                    compileQueue.Enqueue(reqCancel);
                    compileQueue.CancelSession(777ull);
                    compileQueue.WaitForIdle();
                    std::vector<VFXCompileResult> cancelRes;
                    const bool emptyAfterCancel = !compileQueue.PollCompleted(cancelRes) && cancelRes.empty();
                    if (!check(emptyAfterCancel && compileQueue.DiscardedStaleCount() > discBefore,
                               "M20-C3.1 Cancel-on-Close discards pending preview compile without publishing")) {
                        return false;
                    }
                }

                // 5f. Deterministic M21-B3 shader prewarm key export invariant across layout edits
                {
                    const auto p1 = VFXHlslGenerator::ExportPrewarmDescriptors(customGreenDef);
                    const auto p2 = VFXHlslGenerator::ExportPrewarmDescriptors(movedLayoutDef);
                    if (!check(p1.size() == 1u && p2.size() == 1u &&
                                   p1[0].RequiresCustomShader &&
                                   p1[0].PrewarmKey == p2[0].PrewarmKey &&
                                   p1[0].StructuralHash == p2[0].StructuralHash,
                               "M20-C3.1 Deterministic M21-B3 shader prewarm key export matches across layout edits")) {
                        return false;
                    }
                }

                renderer.UnregisterVFXCustomGeneration(equivGen->StructuralHash);
                renderer.UnregisterVFXCustomGeneration(greenGen->StructuralHash);
                compileQueue.Shutdown();
            }

            device.WaitIdle();
            if (!check(GetRHIValidationErrorCount() == 0,
                       "M20-C2.1 & M20-C2.2 & M20-C3.1 GPU compute, bitonic sort, custom DXC shaders & async telemetry pass with 0 NRI errors")) {
                return false;
            }
        }

        timings.clear();
        for (int frame = 0; frame < 10; ++frame)
            render();
        std::ofstream report(captures / "report.txt");
        report << FormatVFXTimingReport(device.GetCapabilities().AdapterName,
                                        RHITypeToString(device.GetBackend()), resolution, resolution, 1,
                                        timings);
        report << "CPU wall time includes submission and queue synchronization; no GPU timestamp claim.\n";
        report << "PASS: texture binding/order/replacement/disable/fallback, material "
                  "tint/cutout/emission/UVs, multiply/alpha/additive blending, normal maps, camera fades, "
                  "opaque depth, MSAA, SDR/HDR readback, odd resize, reference save-reopen, "
                  "continuous particle growth and partial-allocation failure recovery.\n";
        if (!check(report.good(), "Capture metadata written")) {
            return false;
        }

        // M20-C2.2 DeviceEpoch Reset Stress: clean teardown of Epoch-1 RHI objects, backend re-init, and sorted GPU render on Epoch-2
        {
            const RHIType activeBackend = device.GetBackend();
            const uint64_t epoch1 = device.GetEpoch();
            device.WaitIdle();
            copy.Shutdown();
            readback.Shutdown();
            hdrColor.Shutdown();
            oddDepth.Shutdown();
            oddColor.Shutdown();
            depth.Shutdown();
            color.Shutdown();
            renderer.Shutdown();
            RHIMeshRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIMaterial::ReleaseDefaultTextures();
            if (!check(device.Shutdown(), "M20-C2.2 Epoch-1 RHIDevice shutdown cleanly")) {
                return false;
            }

            RHIDeviceDesc reinitDesc{};
            reinitDesc.PreferredBackend = activeBackend;
            reinitDesc.AllowFallback = false;
            reinitDesc.Headless = true;
            if (!check(device.Init(reinitDesc) && device.GetEpoch() > epoch1,
                       "M20-C2.2 RHIDevice re-initialized with bumped DeviceEpoch")) {
                return false;
            }

            RHISceneRenderer renderer2;
            RHITexture color2, depth2;
            if (!check(renderer2.Init(device) &&
                           color2.Init(RHITextureDesc::RenderTarget2D(resolution, resolution)) &&
                           depth2.Init(RHITextureDesc::DepthStencil2D(resolution, resolution)),
                       "M20-C2.2 Epoch-2 RHISceneRenderer initialized with VFXSimulationPass & VFXViewPreparePass")) {
                return false;
            }

            auto epochScene = std::make_shared<Scene>();
            auto ent = epochScene->CreateEntity("Epoch2GpuSorted");
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.InlineDefinition = CreateDefaultParticleEffect("M20C22_Epoch2");
            auto& ed = comp.InlineDefinition.Emitters[0];
            ed.RequestedRoute = VFXExecutionRoute::GPU;
            ed.OutputKind = VFXOutputKind::Billboard;
            ed.Config.MaxParticles = 512u;
            ed.Config.EmissionRate = 0.0f;
            ed.Config.Lifetime = {2.0f, 2.0f};
            ed.Config.StartSize = {0.5f, 0.5f};
            ed.Config.EndSize = {0.5f, 0.5f};
            ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
            ed.Config.Modules.Size = true;
            ed.Config.Modules.Color = true;

            epochScene->OnRuntimeStart(nullptr);
            epochScene->GetVFXSystem().EmitBurst(comp.RuntimeHandle, 64u, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0));
            epochScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);

            SceneRenderSettings eSettings = settings;
            eSettings.EnableToneMapping = false;
            eSettings.EnableBloom = false;
            eSettings.EnableShadows = false;
            eSettings.ClearColor = {0.0f, 0.0f, 0.0f, 1.0f};
            renderer2.RenderScene(epochScene, camera, &color2, &depth2, eSettings);
            auto* eInst = epochScene->GetVFXSystem().GetInstance(comp.RuntimeHandle);
            VFXGpuViewSortReadback rbEpoch2{};
            if (!check(renderer2.InspectVFXViewSortForTest(renderer2.GetLastProductVFXViewKey(), eInst->Emitters[0].GpuPoolKey, rbEpoch2) &&
                           rbEpoch2.Valid && rbEpoch2.VisibleCount == 64u && rbEpoch2.IndirectInstanceNum == 64u,
                       "M20-C2.2 Epoch-2 GPU sorted VFX renders cleanly after DeviceEpoch reset")) {
                return false;
            }
            epochScene->OnRuntimeStop(nullptr);
            device.WaitIdle();
            color2.Shutdown();
            depth2.Shutdown();
            renderer2.Shutdown();
        }
        return check(GetRHIValidationErrorCount() == 0, "M20-C2.2 DeviceEpoch recovery completes with 0 NRI errors");
    }

} // namespace Axle
