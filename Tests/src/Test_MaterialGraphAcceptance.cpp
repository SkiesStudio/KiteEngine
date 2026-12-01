#include "TestWorkspace.hpp"
#include "MaterialGraphTestDraw.hpp"
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(v) do { if (!(v)) { std::cerr << "FAIL " << __LINE__ << ": " #v "\n"; return false; } } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    struct ImGuiHeadlessContext {
        ImGuiContext* Ctx = nullptr;
        ImGuiHeadlessContext() {
            Ctx = ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(1440.0f, 900.0f);
            unsigned char* pixels = nullptr;
            int w = 0, h = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
            io.Fonts->SetTexID(1);
        }
        ~ImGuiHeadlessContext() {
            if (Ctx) ImGui::DestroyContext(Ctx);
        }
    };

    struct ScopedGpuRuntimeShutdown {
        bool Active = true;
        ~ScopedGpuRuntimeShutdown() {
            if (!Active) return;
            RenderService::Get().Shutdown();
            RHIMeshRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIMaterial::ReleaseDefaultTextures();
            RHIDevice::Get().Shutdown();
        }
    };

    bool InitStrictDevice(RHIType backend) {
        RHIDeviceDesc desc{};
        desc.PreferredBackend = backend;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableValidation = true;
        desc.EnableNRIValidation = true;
        auto& dev = RHIDevice::Get();
        if (!dev.Init(desc)) return false;
        if (dev.GetBackend() != backend || dev.IsSoftwareAdapter()) return false;
        return true;
    }

    std::vector<uint8_t> ReadTextureRGBA8(RHITexture* tex, uint32_t width, uint32_t height) {
        if (!tex || !tex->IsValid() || !width || !height) return {};
        auto& device = RHIDevice::Get();
        RHIBuffer readback;
        RHIBufferDesc rbDesc;
        rbDesc.Size = static_cast<size_t>(width) * height * 4u;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        if (!readback.Init(rbDesc)) return {};
        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = width * 4u;
        layout.slicePitch = width * height * 4u;
        nri::TextureRegionDesc region{};
        region.width = width;
        region.height = height;
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *tex->GetNative(), region);
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const void* ptr = readback.Map();
        if (!ptr) return {};
        std::vector<uint8_t> pixels(rbDesc.Size);
        std::memcpy(pixels.data(), ptr, pixels.size());
        readback.Unmap();
        return pixels;
    }

    bool WriteTGARGBA8(const std::filesystem::path& path, uint16_t width, uint16_t height,
                       const std::vector<uint8_t>& rgba) {
        if (rgba.size() != static_cast<size_t>(width) * height * 4u) return false;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream.is_open()) return false;
        uint8_t header[18]{};
        header[2] = 2;
        header[12] = static_cast<uint8_t>(width & 0xFFu);
        header[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        header[14] = static_cast<uint8_t>(height & 0xFFu);
        header[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        header[16] = 32;
        header[17] = 0x28;
        stream.write(reinterpret_cast<const char*>(header), sizeof(header));
        for (size_t i = 0; i < rgba.size(); i += 4u) {
            const uint8_t bgra[4] = {rgba[i + 2u], rgba[i + 1u], rgba[i], rgba[i + 3u]};
            stream.write(reinterpret_cast<const char*>(bgra), 4);
        }
        return stream.good();
    }

    bool GenerateReferenceTextures(const std::filesystem::path& assetsRoot) {
        const uint16_t W = 128, H = 128;
        auto fill = [&](const std::string& relPath, auto&& fn) {
            std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4u, 255);
            for (uint16_t y = 0; y < H; ++y) {
                for (uint16_t x = 0; x < W; ++x) {
                    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
                    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
                    const auto px = fn(u, v, x, y);
                    const size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
                    rgba[idx + 0] = px[0];
                    rgba[idx + 1] = px[1];
                    rgba[idx + 2] = px[2];
                    rgba[idx + 3] = px[3];
                }
            }
            return WriteTGARGBA8(assetsRoot / relPath, W, H, rgba);
        };
        auto u8 = [](float x) -> uint8_t {
            return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(x * 255.0f)), 0, 255));
        };

        // 1) Packed ORM (R=AO, G=Roughness, B=Metallic) with brushed streaks
        CHECK(fill("textures/orm_packed.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float brush = 0.5f + 0.5f * std::sin(v * 64.0f * 3.14159f + 0.4f * std::sin(u * 12.0f));
            const float ao = 0.80f + 0.18f * brush;
            const float rough = 0.16f + 0.14f * (1.0f - brush);
            const float metal = 0.88f + 0.10f * brush;
            return {u8(ao), u8(rough), u8(metal), 255};
        }));

        // 2) Anisotropic FlowMap (RG directional tangent rotation + A mask)
        CHECK(fill("textures/flow_aniso.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float angle = (u - 0.5f) * 1.4f + (v - 0.5f) * 0.6f;
            const float r = 0.5f + 0.45f * std::cos(angle);
            const float g = 0.5f + 0.45f * std::sin(angle);
            return {u8(r), u8(g), 128, 240};
        }));

        // 3) Base Normal & Detail Normal (micro-flake / brushed normal grain)
        CHECK(fill("textures/base_normal.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float nx = 0.5f + 0.06f * std::sin(u * 12.566f);
            const float ny = 0.5f + 0.06f * std::cos(v * 12.566f);
            return {u8(nx), u8(ny), 248, 255};
        }));
        CHECK(fill("textures/detail_normal.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float nx = 0.5f + 0.12f * std::sin((u + v) * 50.265f);
            const float ny = 0.5f + 0.12f * std::cos((u - v) * 50.265f);
            return {u8(nx), u8(ny), 242, 255};
        }));

        // 4) Coat Mask (spatial clearcoat variation across top/equator bands)
        CHECK(fill("textures/coat_mask.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float band = (std::sin(v * 12.566f) > -0.4f) ? 1.0f : 0.35f;
            const float c = band * (0.85f + 0.15f * std::cos(u * 12.566f));
            return {u8(c), u8(c), u8(c), 255};
        }));

        // 5) Cloth Weave Albedo (woven crimson/velvet crisscross threads)
        CHECK(fill("textures/cloth_weave.tga", [&](float u, float v, uint16_t x, uint16_t y) -> std::array<uint8_t, 4> {
            const bool warp = ((x / 4u + y / 4u) & 1u) == 0u;
            const float w = warp ? 0.96f : 0.66f;
            const float rib = 0.90f + 0.10f * std::sin((warp ? u : v) * 100.53f);
            return {u8(w * rib), u8(0.75f * w * rib), u8(0.78f * w * rib), 255};
        }));

        // 6) SSS Albedo & Thickness Map
        CHECK(fill("textures/sss_albedo.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float vein = 0.90f + 0.10f * std::sin((u * 3.0f + v * 5.0f) * 6.283f);
            return {u8(vein), u8(0.92f * vein), u8(0.86f * vein), 255};
        }));
        CHECK(fill("textures/sss_thickness.tga", [&](float u, float v, uint16_t, uint16_t) -> std::array<uint8_t, 4> {
            const float dx = (u - 0.5f), dy = (v - 0.5f);
            const float t = std::clamp(0.35f + 0.65f * (1.0f - std::sqrt(dx * dx + dy * dy) * 1.3f), 0.2f, 1.0f);
            return {u8(t), u8(t), u8(t), 255};
        }));

        // 7) High-contrast opaque refraction reference grid/checkerboard
        CHECK(fill("textures/refraction_backdrop.tga", [&](float, float, uint16_t x, uint16_t y) -> std::array<uint8_t, 4> {
            const uint32_t cellX = x / 16u;
            const uint32_t cellY = y / 16u;
            const bool gridLine = (x % 16u < 2u) || (y % 16u < 2u);
            if (gridLine) return {245, 210, 55, 255};
            const bool dark = ((cellX + cellY) & 1u) == 0u;
            return dark ? std::array<uint8_t, 4>{25, 65, 130, 255}
                        : std::array<uint8_t, 4>{215, 70, 50, 255};
        }));

        return true;
    }

    struct FixtureSpec {
        std::string Name;
        std::string AssetRelPath;
        uint64_t ExpectedUUID = 0;
        std::vector<std::string> RequiredVariants;
    };

    bool SaveStudioDocWithUUID(MaterialGraphStudioPanel& panel,
                               MaterialGraphDocument doc,
                               const std::filesystem::path& path,
                               std::function<bool(MaterialGraphSession&)> buildFn) {
        std::string err;
        MaterialGraphDiagnostic diag;
        auto& sess = panel.Session();
        // Close existing dirty flag cleanly before loading candidate
        if (!sess.LoadDocument(std::move(doc), path, &diag)) {
            std::cerr << "LoadDocument failed: " << diag.Message << "\n";
            return false;
        }
        if (!buildFn(sess)) {
            std::cerr << "Authoring buildFn failed for " << PathToUtf8(path) << "\n";
            return false;
        }
        if (!panel.SaveDocument(&err)) {
            std::cerr << "SaveDocument failed for " << PathToUtf8(path) << ": " << err << "\n";
            return false;
        }
        return true;
    }

    bool AuthorStudioFixtures(const std::filesystem::path& projectDir) {
        ImGuiHeadlessContext ui;
        const auto assetsRoot = projectDir / "assets";
        std::filesystem::create_directories(assetsRoot / "materials");
        std::filesystem::create_directories(assetsRoot / "scenes");
        std::filesystem::create_directories(assetsRoot / "textures");
        FileSystem::SetAssetDirectory(assetsRoot);

        CHECK(GenerateReferenceTextures(assetsRoot));

        MaterialGraphStudioPanel panel;
        panel.SetAutoCompile(false);

        auto addParam = [](MaterialGraphSession& s, std::string name, MaterialValue val, std::array<float, 2> pos) -> uint64_t {
            if (!s.AddParameter(name, std::move(val))) return 0;
            return s.AddNode("ParameterRef", pos, std::nullopt, {},
                             {{"parameter", std::move(name), {}}});
        };
        auto addTex = [](MaterialGraphSession& s, std::string texPath, std::string cs, std::string samp,
                         std::string fb, std::array<float, 2> pos) -> uint64_t {
            return s.AddNode("SampleTexture2D", pos, std::nullopt, {
                {"texturePath", std::move(texPath), {}},
                {"colorSpace", std::move(cs), {}},
                {"sampler", std::move(samp), {}},
                {"fallback", std::move(fb), {}}
            });
        };

        // 1) M_CoatedPaint.kiteasset: Clearcoat metallic paint with BlendNormal + Fresnel + Detail Normal
        {
            auto doc = MaterialGraph::Create("M_CoatedPaint");
            doc.Identity = 0xA16E050100000001ULL;
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.DepthWrite = true;
            doc.Nodes[0].EditorPosition = {620.0f, 120.0f};
            CHECK(SaveStudioDocWithUUID(panel, std::move(doc), assetsRoot / "materials/M_CoatedPaint.kiteasset",
                [&](MaterialGraphSession& s) {
                    if (!s.SetNodeSignature(1, 3)) return false; // Extended (17 pins)
                    const uint64_t baseColorP = addParam(s, "BaseColorTint", {MaterialValueType::Float3, {0.58f, 0.035f, 0.055f}}, {-520.0f, -180.0f});
                    const uint64_t rimColorP = addParam(s, "RimFlakeColor", {MaterialValueType::Float3, {0.95f, 0.34f, 0.14f}}, {-520.0f, -60.0f});
                    const uint64_t coatStrP = addParam(s, "CoatStrength", {MaterialValueType::Float, {1.0f}}, {-260.0f, 320.0f});
                    const uint64_t coatRoughP = addParam(s, "CoatRoughness", {MaterialValueType::Float, {0.06f}}, {180.0f, 380.0f});
                    const uint64_t tilingP = addParam(s, "DetailTiling", {MaterialValueType::Float2, {3.0f, 3.0f}}, {-820.0f, 160.0f});

                    const uint64_t uv = s.AddNode("InputUV", {-820.0f, 40.0f});
                    const uint64_t tileOff = s.AddNode("TilingAndOffset", {-580.0f, 80.0f});
                    const uint64_t fresnel = s.AddNode("Fresnel", {-520.0f, -300.0f});
                    if (!s.SetPinDefault(fresnel, "power", {MaterialValueType::Float, {3.0f}})) return false;
                    const uint64_t lerpCol = s.AddNode("Lerp", {-200.0f, -160.0f});
                    if (!s.SetNodeSignature(lerpCol, 2)) return false; // Float3

                    const uint64_t texCoat = addTex(s, "textures/coat_mask.tga", "Linear", "LinearRepeat", "Error", {-320.0f, 200.0f});
                    const uint64_t mulCoat = s.AddNode("Multiply", {-40.0f, 240.0f});
                    const uint64_t clampCoat = s.AddNode("Clamp", {200.0f, 240.0f});
                    const uint64_t splitCoat = s.AddNode("Split", {-180.0f, 180.0f});
                    if (!s.SetNodeSignature(splitCoat, 2)) return false; // Float4

                    const uint64_t texBaseN = addTex(s, "textures/base_normal.tga", "Linear", "LinearRepeat", "FlatNormal", {-320.0f, 40.0f});
                    const uint64_t unpackBase = s.AddNode("UnpackNormal", {-80.0f, 40.0f});
                    const uint64_t texDetN = addTex(s, "textures/detail_normal.tga", "Linear", "LinearRepeat", "FlatNormal", {-320.0f, 460.0f});
                    const uint64_t unpackDet = s.AddNode("UnpackNormal", {-80.0f, 460.0f});
                    const uint64_t blendN = s.AddNode("BlendNormal", {200.0f, 80.0f});

                    const uint64_t cMetal = s.AddNode("Constant", {200.0f, -60.0f});
                    if (!s.SetNodeProperty(cMetal, "value", MaterialValue{MaterialValueType::Float, {0.32f}})) return false;
                    const uint64_t cRough = s.AddNode("Constant", {200.0f, -140.0f});
                    if (!s.SetNodeProperty(cRough, "value", MaterialValue{MaterialValueType::Float, {0.22f}})) return false;

                    return baseColorP && rimColorP && coatStrP && coatRoughP && tilingP && uv && tileOff &&
                        fresnel && lerpCol && texCoat && mulCoat && clampCoat && splitCoat &&
                        texBaseN && unpackBase && texDetN && unpackDet && blendN && cMetal && cRough &&
                        s.ConnectPins({uv, "uv"}, {tileOff, "uv"}) &&
                        s.ConnectPins({tilingP, "value"}, {tileOff, "tiling"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texBaseN, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texDetN, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texCoat, "uv"}) &&
                        s.ConnectPins({baseColorP, "value"}, {lerpCol, "a"}) &&
                        s.ConnectPins({rimColorP, "value"}, {lerpCol, "b"}) &&
                        s.ConnectPins({fresnel, "result"}, {lerpCol, "alpha"}) &&
                        s.ConnectPins({lerpCol, "result"}, {1, "BaseColor"}) &&
                        s.ConnectPins({cMetal, "value"}, {1, "Metallic"}) &&
                        s.ConnectPins({cRough, "value"}, {1, "Roughness"}) &&
                        s.ConnectPins({texBaseN, "rgb"}, {unpackBase, "rgb"}) &&
                        s.ConnectPins({texDetN, "rgb"}, {unpackDet, "rgb"}) &&
                        s.ConnectPins({unpackBase, "normal"}, {blendN, "base"}) &&
                        s.ConnectPins({unpackDet, "normal"}, {blendN, "detail"}) &&
                        s.ConnectPins({blendN, "normal"}, {1, "Normal"}) &&
                        s.ConnectPins({texCoat, "rgba"}, {splitCoat, "in"}) &&
                        s.ConnectPins({splitCoat, "r"}, {mulCoat, "a"}) &&
                        s.ConnectPins({coatStrP, "value"}, {mulCoat, "b"}) &&
                        s.ConnectPins({mulCoat, "result"}, {clampCoat, "x"}) &&
                        s.ConnectPins({clampCoat, "result"}, {1, "Clearcoat"}) &&
                        s.ConnectPins({coatRoughP, "value"}, {1, "ClearcoatRoughness"});
                }));
        }

        // 2) M_BrushedMetal.kiteasset: Packed ORM + FlowMap + Detail Normal + Split + Clamp + Anisotropy
        {
            auto doc = MaterialGraph::Create("M_BrushedMetal");
            doc.Identity = 0xA16E050100000002ULL;
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.DepthWrite = true;
            doc.Nodes[0].EditorPosition = {640.0f, 120.0f};
            CHECK(SaveStudioDocWithUUID(panel, std::move(doc), assetsRoot / "materials/M_BrushedMetal.kiteasset",
                [&](MaterialGraphSession& s) {
                    if (!s.SetNodeSignature(1, 3)) return false;
                    const uint64_t tintP = addParam(s, "MetalTint", {MaterialValueType::Float3, {0.84f, 0.87f, 0.91f}}, {-260.0f, -180.0f});
                    const uint64_t anisoStrP = addParam(s, "AnisoStrength", {MaterialValueType::Float, {0.88f}}, {-260.0f, 340.0f});
                    const uint64_t anisoRotP = addParam(s, "AnisoRotation", {MaterialValueType::Float, {0.12f}}, {-260.0f, 440.0f});
                    const uint64_t roughScaleP = addParam(s, "RoughnessScale", {MaterialValueType::Float, {0.82f}}, {-260.0f, 20.0f});

                    const uint64_t uv = s.AddNode("InputUV", {-820.0f, 80.0f});
                    const uint64_t tileOff = s.AddNode("TilingAndOffset", {-620.0f, 80.0f});
                    s.SetPinDefault(tileOff, "tiling", {MaterialValueType::Float2, {2.0f, 2.0f}});

                    const uint64_t texORM = addTex(s, "textures/orm_packed.tga", "Linear", "LinearRepeat", "White", {-400.0f, -40.0f});
                    const uint64_t splitORM = s.AddNode("Split", {-140.0f, -40.0f});
                    if (!s.SetNodeSignature(splitORM, 2)) return false;
                    const uint64_t mulRough = s.AddNode("Multiply", {100.0f, -20.0f});
                    const uint64_t clampRough = s.AddNode("Clamp", {320.0f, -20.0f});
                    if (!s.SetPinDefault(clampRough, "min", {MaterialValueType::Float, {0.06f}}) ||
                        !s.SetPinDefault(clampRough, "max", {MaterialValueType::Float, {0.95f}})) return false;

                    const uint64_t texFlow = addTex(s, "textures/flow_aniso.tga", "Linear", "LinearRepeat", "White", {-400.0f, 220.0f});
                    const uint64_t splitFlow = s.AddNode("Split", {-140.0f, 220.0f});
                    if (!s.SetNodeSignature(splitFlow, 2)) return false;
                    const uint64_t mulAniso = s.AddNode("Multiply", {160.0f, 320.0f});
                    const uint64_t addRot = s.AddNode("Add", {160.0f, 430.0f});

                    const uint64_t texNorm = addTex(s, "textures/detail_normal.tga", "Linear", "LinearRepeat", "FlatNormal", {-400.0f, 480.0f});
                    const uint64_t unpackN = s.AddNode("UnpackNormal", {-80.0f, 480.0f});

                    return tintP && anisoStrP && anisoRotP && roughScaleP && uv && tileOff &&
                        texORM && splitORM && mulRough && clampRough &&
                        texFlow && splitFlow && mulAniso && addRot && texNorm && unpackN &&
                        s.ConnectPins({uv, "uv"}, {tileOff, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texORM, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texFlow, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texNorm, "uv"}) &&
                        s.ConnectPins({tintP, "value"}, {1, "BaseColor"}) &&
                        s.ConnectPins({texORM, "rgba"}, {splitORM, "in"}) &&
                        s.ConnectPins({splitORM, "r"}, {1, "AO"}) &&
                        s.ConnectPins({splitORM, "b"}, {1, "Metallic"}) &&
                        s.ConnectPins({splitORM, "g"}, {mulRough, "a"}) &&
                        s.ConnectPins({roughScaleP, "value"}, {mulRough, "b"}) &&
                        s.ConnectPins({mulRough, "result"}, {clampRough, "x"}) &&
                        s.ConnectPins({clampRough, "result"}, {1, "Roughness"}) &&
                        s.ConnectPins({texFlow, "rgba"}, {splitFlow, "in"}) &&
                        s.ConnectPins({splitFlow, "a"}, {mulAniso, "a"}) &&
                        s.ConnectPins({anisoStrP, "value"}, {mulAniso, "b"}) &&
                        s.ConnectPins({mulAniso, "result"}, {1, "Anisotropy"}) &&
                        s.ConnectPins({splitFlow, "r"}, {addRot, "a"}) &&
                        s.ConnectPins({anisoRotP, "value"}, {addRot, "b"}) &&
                        s.ConnectPins({addRot, "result"}, {1, "AnisotropyRotation"}) &&
                        s.ConnectPins({texNorm, "rgb"}, {unpackN, "rgb"}) &&
                        s.ConnectPins({unpackN, "normal"}, {1, "Normal"});
                }));
        }

        // 3) M_SheenCloth.kiteasset: Woven sheen fabric using Combine, OneMinus, Add, Fresnel, DetailNormal
        {
            auto doc = MaterialGraph::Create("M_SheenCloth");
            doc.Identity = 0xA16E050100000003ULL;
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.DepthWrite = true;
            doc.Nodes[0].EditorPosition = {620.0f, 120.0f};
            CHECK(SaveStudioDocWithUUID(panel, std::move(doc), assetsRoot / "materials/M_SheenCloth.kiteasset",
                [&](MaterialGraphSession& s) {
                    if (!s.SetNodeSignature(1, 3)) return false;
                    const uint64_t clothTintP = addParam(s, "ClothTint", {MaterialValueType::Float3, {0.34f, 0.06f, 0.09f}}, {-480.0f, -140.0f});
                    const uint64_t sheenRoughP = addParam(s, "SheenRoughness", {MaterialValueType::Float, {0.28f}}, {180.0f, 340.0f});
                    const uint64_t weaveTileP = addParam(s, "WeaveTiling", {MaterialValueType::Float, {4.0f}}, {-820.0f, 180.0f});

                    const uint64_t uv = s.AddNode("InputUV", {-820.0f, 40.0f});
                    const uint64_t combineTile = s.AddNode("Combine", {-640.0f, 160.0f});
                    const uint64_t tileOff = s.AddNode("TilingAndOffset", {-440.0f, 80.0f});
                    const uint64_t texWeave = addTex(s, "textures/cloth_weave.tga", "sRGB", "LinearRepeat", "White", {-220.0f, 0.0f});
                    const uint64_t mulBase = s.AddNode("Multiply", {100.0f, -80.0f});
                    if (!s.SetNodeSignature(mulBase, 7)) return false;

                    const uint64_t fresnel = s.AddNode("Fresnel", {-380.0f, -240.0f});
                    if (!s.SetPinDefault(fresnel, "power", {MaterialValueType::Float, {2.0f}})) return false;
                    const uint64_t oneMinus = s.AddNode("OneMinus", {-160.0f, -240.0f});
                    const uint64_t scaleRough = s.AddNode("Multiply", {40.0f, -240.0f});
                    if (!s.SetPinDefault(scaleRough, "b", {MaterialValueType::Float, {0.10f}})) return false;
                    const uint64_t addRough = s.AddNode("Add", {240.0f, -240.0f});
                    if (!s.SetPinDefault(addRough, "b", {MaterialValueType::Float, {0.78f}})) return false;

                    const uint64_t cSheen = s.AddNode("Constant", {180.0f, 220.0f});
                    if (!s.SetNodeProperty(cSheen, "value", MaterialValue{MaterialValueType::Float3, {1.0f, 0.85f, 0.65f}})) return false;
                    const uint64_t texDetN = addTex(s, "textures/detail_normal.tga", "Linear", "LinearRepeat", "FlatNormal", {-180.0f, 220.0f});
                    const uint64_t unpackN = s.AddNode("UnpackNormal", {60.0f, 160.0f});

                    return clothTintP && sheenRoughP && weaveTileP && uv && combineTile && tileOff &&
                        texWeave && mulBase && fresnel && oneMinus && scaleRough && addRough &&
                        cSheen && texDetN && unpackN &&
                        s.ConnectPins({weaveTileP, "value"}, {combineTile, "r"}) &&
                        s.ConnectPins({weaveTileP, "value"}, {combineTile, "g"}) &&
                        s.ConnectPins({uv, "uv"}, {tileOff, "uv"}) &&
                        s.ConnectPins({combineTile, "rg"}, {tileOff, "tiling"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texWeave, "uv"}) &&
                        s.ConnectPins({tileOff, "uv"}, {texDetN, "uv"}) &&
                        s.ConnectPins({texWeave, "rgb"}, {mulBase, "a"}) &&
                        s.ConnectPins({clothTintP, "value"}, {mulBase, "b"}) &&
                        s.ConnectPins({mulBase, "result"}, {1, "BaseColor"}) &&
                        s.ConnectPins({fresnel, "result"}, {oneMinus, "x"}) &&
                        s.ConnectPins({oneMinus, "result"}, {scaleRough, "a"}) &&
                        s.ConnectPins({scaleRough, "result"}, {addRough, "a"}) &&
                        s.ConnectPins({addRough, "result"}, {1, "Roughness"}) &&
                        s.ConnectPins({texDetN, "rgb"}, {unpackN, "rgb"}) &&
                        s.ConnectPins({unpackN, "normal"}, {1, "Normal"}) &&
                        s.ConnectPins({cSheen, "value"}, {1, "SheenColor"}) &&
                        s.ConnectPins({sheenRoughP, "value"}, {1, "SheenRoughness"});
                }));
        }

        // 4) M_SubsurfaceWax.kiteasset: Subsurface scattering wax/marble with Power, Subtract, Split
        {
            auto doc = MaterialGraph::Create("M_SubsurfaceWax");
            doc.Identity = 0xA16E050100000004ULL;
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.DepthWrite = true;
            doc.Nodes[0].EditorPosition = {620.0f, 120.0f};
            CHECK(SaveStudioDocWithUUID(panel, std::move(doc), assetsRoot / "materials/M_SubsurfaceWax.kiteasset",
                [&](MaterialGraphSession& s) {
                    if (!s.SetNodeSignature(1, 3)) return false;
                    const uint64_t waxTintP = addParam(s, "WaxTint", {MaterialValueType::Float3, {0.92f, 0.78f, 0.68f}}, {-460.0f, -120.0f});
                    const uint64_t sssColorP = addParam(s, "SSSColor", {MaterialValueType::Float3, {1.0f, 0.28f, 0.08f}}, {140.0f, 220.0f});
                    const uint64_t sssRadiusP = addParam(s, "SSSRadius", {MaterialValueType::Float, {5.5f}}, {-180.0f, 340.0f});

                    const uint64_t uv = s.AddNode("InputUV", {-760.0f, 80.0f});
                    const uint64_t texAlb = addTex(s, "textures/sss_albedo.tga", "sRGB", "LinearRepeat", "White", {-460.0f, 40.0f});
                    const uint64_t mulAlb = s.AddNode("Multiply", {-80.0f, -40.0f});
                    if (!s.SetNodeSignature(mulAlb, 7)) return false;

                    const uint64_t texThick = addTex(s, "textures/sss_thickness.tga", "Linear", "LinearRepeat", "White", {-460.0f, 220.0f});
                    const uint64_t splitT = s.AddNode("Split", {-240.0f, 200.0f});
                    if (!s.SetNodeSignature(splitT, 2)) return false;
                    const uint64_t powT = s.AddNode("Power", {-40.0f, 180.0f});
                    if (!s.SetPinDefault(powT, "exponent", {MaterialValueType::Float, {1.35f}})) return false;
                    const uint64_t mulRad = s.AddNode("Multiply", {180.0f, 300.0f});

                    const uint64_t subRough = s.AddNode("Subtract", {160.0f, 60.0f});
                    if (!s.SetPinDefault(subRough, "a", {MaterialValueType::Float, {0.42f}})) return false;
                    const uint64_t mulRoughScale = s.AddNode("Multiply", {-40.0f, 60.0f});
                    if (!s.SetPinDefault(mulRoughScale, "b", {MaterialValueType::Float, {0.14f}})) return false;

                    return waxTintP && sssColorP && sssRadiusP && uv && texAlb && mulAlb &&
                        texThick && splitT && powT && mulRad && subRough && mulRoughScale &&
                        s.ConnectPins({uv, "uv"}, {texAlb, "uv"}) &&
                        s.ConnectPins({uv, "uv"}, {texThick, "uv"}) &&
                        s.ConnectPins({texAlb, "rgb"}, {mulAlb, "a"}) &&
                        s.ConnectPins({waxTintP, "value"}, {mulAlb, "b"}) &&
                        s.ConnectPins({mulAlb, "result"}, {1, "BaseColor"}) &&
                        s.ConnectPins({texThick, "rgba"}, {splitT, "in"}) &&
                        s.ConnectPins({splitT, "r"}, {powT, "base"}) &&
                        s.ConnectPins({powT, "result"}, {mulRad, "a"}) &&
                        s.ConnectPins({sssRadiusP, "value"}, {mulRad, "b"}) &&
                        s.ConnectPins({mulRad, "result"}, {1, "SubsurfaceRadius"}) &&
                        s.ConnectPins({sssColorP, "value"}, {1, "SubsurfaceColor"}) &&
                        s.ConnectPins({splitT, "r"}, {mulRoughScale, "a"}) &&
                        s.ConnectPins({mulRoughScale, "result"}, {subRough, "b"}) &&
                        s.ConnectPins({subRough, "result"}, {1, "Roughness"});
                }));
        }

        // 5) M_RefractiveGlass.kiteasset: Signature 4 (21 pins), Transparent, IOR/Thickness/Absorption/Dispersion
        {
            auto doc = MaterialGraph::Create("M_RefractiveGlass");
            doc.Identity = 0xA16E050100000005ULL;
            doc.SurfaceType = "Transparent";
            doc.CullMode = "Back";
            doc.DepthWrite = false;
            doc.Nodes[0].EditorPosition = {620.0f, 120.0f};
            CHECK(SaveStudioDocWithUUID(panel, std::move(doc), assetsRoot / "materials/M_RefractiveGlass.kiteasset",
                [&](MaterialGraphSession& s) {
                    if (!s.SetNodeSignature(1, 4)) return false; // Optical & Refractive (21 pins)
                    const uint64_t tintP = addParam(s, "GlassTint", {MaterialValueType::Float3, {0.86f, 0.96f, 1.0f}}, {-300.0f, -120.0f});
                    const uint64_t opP = addParam(s, "GlassOpacity", {MaterialValueType::Float, {0.14f}}, {-300.0f, 160.0f});
                    const uint64_t strP = addParam(s, "RefractionStrength", {MaterialValueType::Float, {1.0f}}, {-300.0f, 250.0f});
                    const uint64_t thickP = addParam(s, "GlassThickness", {MaterialValueType::Float, {0.65f}}, {-300.0f, 340.0f});
                    const uint64_t absP = addParam(s, "AbsorptionColor", {MaterialValueType::Float3, {0.35f, 0.06f, 0.03f}}, {-300.0f, 430.0f});
                    const uint64_t iorP = addParam(s, "GlassIOR", {MaterialValueType::Float, {1.52f}}, {-300.0f, 520.0f});
                    const uint64_t dispP = addParam(s, "Dispersion", {MaterialValueType::Float, {0.42f}}, {-300.0f, 610.0f});

                    const uint64_t cBase = s.AddNode("Constant", {120.0f, -140.0f});
                    if (!s.SetNodeProperty(cBase, "value", MaterialValue{MaterialValueType::Float3, {0.95f, 0.98f, 1.0f}})) return false;
                    const uint64_t cRough = s.AddNode("Constant", {120.0f, -40.0f});
                    if (!s.SetNodeProperty(cRough, "value", MaterialValue{MaterialValueType::Float, {0.06f}})) return false;
                    const uint64_t fresnel = s.AddNode("Fresnel", {-60.0f, 40.0f});
                    if (!s.SetPinDefault(fresnel, "power", {MaterialValueType::Float, {4.0f}})) return false;
                    const uint64_t addOp = s.AddNode("Add", {140.0f, 140.0f});
                    const uint64_t mulF = s.AddNode("Multiply", {0.0f, 120.0f});
                    if (!s.SetPinDefault(mulF, "b", {MaterialValueType::Float, {0.15f}})) return false;

                    return tintP && opP && strP && thickP && absP && iorP && dispP &&
                        cBase && cRough && fresnel && addOp && mulF &&
                        s.ConnectPins({cBase, "value"}, {1, "BaseColor"}) &&
                        s.ConnectPins({cRough, "value"}, {1, "Roughness"}) &&
                        s.ConnectPins({fresnel, "result"}, {mulF, "a"}) &&
                        s.ConnectPins({mulF, "result"}, {addOp, "a"}) &&
                        s.ConnectPins({opP, "value"}, {addOp, "b"}) &&
                        s.ConnectPins({addOp, "result"}, {1, "Opacity"}) &&
                        s.ConnectPins({strP, "value"}, {1, "RefractionStrength"}) &&
                        s.ConnectPins({thickP, "value"}, {1, "Thickness"}) &&
                        s.ConnectPins({tintP, "value"}, {1, "RefractionTint"}) &&
                        s.ConnectPins({absP, "value"}, {1, "AbsorptionColor"}) &&
                        s.ConnectPins({iorP, "value"}, {1, "IOR"}) &&
                        s.ConnectPins({dispP, "value"}, {1, "Dispersion"});
                }));
        }

        // Write Project & Reference Scene referencing all 5 fixtures + shared instance override + refraction backdrop
        {
            auto proj = Project::New(projectDir);
            auto& cfg = proj->GetConfig();
            cfg.Name = "MaterialGraphReference";
            cfg.StartScene = "scenes/MAT_Reference.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.RHIBackend = "Direct3D12";
            CHECK(ProjectSerializer(proj).Serialize(projectDir / "MaterialGraphStudio.kiteproj"));
        }

        auto scene = std::make_shared<Scene>();
        {
            Entity keyLight = scene->CreateEntity("MAT_KeyLight");
            auto& dlc = keyLight.AddComponent<DirectionalLightComponent>();
            dlc.Azimuth = 35.0f;
            dlc.Elevation = 48.0f;
            dlc.Color = glm::vec3(1.0f, 0.97f, 0.93f);
            dlc.Intensity = 2.6f;
            dlc.AmbientIntensity = 0.25f;
            dlc.CastShadows = false;
        }
        {
            Entity fillLight = scene->CreateEntity("MAT_FillLight");
            fillLight.GetComponent<TransformComponent>().Translation = {-4.5f, 3.0f, 3.5f};
            auto& plc = fillLight.AddComponent<PointLightComponent>();
            plc.Color = {0.72f, 0.84f, 1.0f};
            plc.Intensity = 65.0f;
            plc.Radius = 18.0f;
        }
        {
            Entity cam = scene->CreateEntity("MAT_Camera");
            cam.GetComponent<TransformComponent>().Translation = {0.0f, 0.0f, 6.2f};
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 45.0f;
            cc.NearClip = 0.1f;
            cc.FarClip = 100.0f;
        }
        {
            Entity backdrop = scene->CreateEntity("MAT_RefractionBackdrop");
            backdrop.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            backdrop.GetComponent<TransformComponent>().Translation = {2.6f, -1.05f, -0.75f};
            backdrop.GetComponent<TransformComponent>().Scale = {2.4f, 2.0f, 0.15f};
            auto& bm = backdrop.AddComponent<MaterialComponent>();
            bm.AlbedoPath = "textures/refraction_backdrop.tga";
            bm.UseAlbedoMap = true;
            bm.AlbedoColor = glm::vec4(1.0f);
            bm.Roughness = 0.85f;
        }

        auto addSphere = [&](const char* tag, const glm::vec3& pos, uint64_t uuid, const char* relPath) -> Entity {
            Entity e = scene->CreateEntity(tag);
            e.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            e.GetComponent<TransformComponent>().Translation = pos;
            e.GetComponent<TransformComponent>().Scale = glm::vec3(0.85f);
            auto& m = e.AddComponent<MaterialComponent>();
            m.SetMaterialGraphAsset(UUID(uuid), relPath);
            return e;
        };

        addSphere("MAT_CoatedPaint", {-2.6f, 1.05f, 0.0f}, 0xA16E050100000001ULL, "materials/M_CoatedPaint.kiteasset");
        addSphere("MAT_BrushedMetal", {0.0f, 1.05f, 0.0f}, 0xA16E050100000002ULL, "materials/M_BrushedMetal.kiteasset");
        addSphere("MAT_SheenCloth", {2.6f, 1.05f, 0.0f}, 0xA16E050100000003ULL, "materials/M_SheenCloth.kiteasset");
        addSphere("MAT_SubsurfaceWax", {-2.6f, -1.05f, 0.0f}, 0xA16E050100000004ULL, "materials/M_SubsurfaceWax.kiteasset");

        {
            Entity instOverride = addSphere("MAT_CoatedPaint_InstanceOverride", {0.0f, -1.05f, 0.0f},
                                            0xA16E050100000001ULL, "materials/M_CoatedPaint.kiteasset");
            auto& im = instOverride.GetComponent<MaterialComponent>();
            im.GraphInstance.Overrides["BaseColorTint"] = MaterialValue{MaterialValueType::Float3, {0.03f, 0.16f, 0.65f}};
            im.GraphInstance.Overrides["RimFlakeColor"] = MaterialValue{MaterialValueType::Float3, {0.22f, 0.78f, 1.0f}};
            im.GraphInstance.Overrides["CoatStrength"] = MaterialValue{MaterialValueType::Float, {0.55f}};
        }

        addSphere("MAT_RefractiveGlass", {2.6f, -1.05f, 0.55f}, 0xA16E050100000005ULL, "materials/M_RefractiveGlass.kiteasset");

        CHECK(SceneSerializer(scene.get()).Serialize(assetsRoot / "scenes/MAT_Reference.kitescene"));
        return true;
    }

    bool CopyDirectoryRecursive(const std::filesystem::path& src, const std::filesystem::path& dst) {
        std::error_code ec;
        if (!std::filesystem::exists(src, ec) || ec) {
            std::cerr << "CopyDirectoryRecursive missing source '" << PathToUtf8(src) << "': " << ec.message() << "\n";
            return false;
        }
        std::filesystem::remove_all(dst, ec);
        if (ec) {
            std::cerr << "CopyDirectoryRecursive remove_all failed for '" << PathToUtf8(dst) << "': " << ec.message() << "\n";
            return false;
        }
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
            if (ec) {
                std::cerr << "CopyDirectoryRecursive create_directories failed for '" << PathToUtf8(dst.parent_path()) << "': " << ec.message() << "\n";
                return false;
            }
        }
        std::filesystem::copy(src, dst, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            std::cerr << "CopyDirectoryRecursive copy failed '" << PathToUtf8(src) << "' -> '" << PathToUtf8(dst) << "': " << ec.message() << "\n";
            return false;
        }
        return true;
    }

    std::string BackendName(RHIType b) {
        return b == RHIType::Vulkan ? "vulkan" : "dx12";
    }

    bool RunAcceptanceSuite(RHIType backend,
                            const std::filesystem::path& fixturesDir,
                            const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        const uint64_t validationBaseline = GetRHIValidationErrorCount();
        CHECK(InitStrictDevice(backend));
        RHIMeshRegistry::Get().Init();
        CHECK(RenderService::Get().Init());
        ScopedGpuRuntimeShutdown runtimeGuard;

        const auto workProjDir = workspace / ("proj_" + BackendName(backend));
        CHECK(CopyDirectoryRecursive(fixturesDir, workProjDir));
        const auto assetsRoot = workProjDir / "assets";
        FileSystem::SetAssetDirectory(assetsRoot);
        AssetManager::Init(assetsRoot);

        static const std::vector<FixtureSpec> specs = {
            {"CoatedPaint", "materials/M_CoatedPaint.kiteasset", 0xA16E050100000001ULL,
             {"VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"}},
            {"BrushedMetal", "materials/M_BrushedMetal.kiteasset", 0xA16E050100000002ULL,
             {"VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"}},
            {"SheenCloth", "materials/M_SheenCloth.kiteasset", 0xA16E050100000003ULL,
             {"VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"}},
            {"SubsurfaceWax", "materials/M_SubsurfaceWax.kiteasset", 0xA16E050100000004ULL,
             {"VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"}},
            {"RefractiveGlass", "materials/M_RefractiveGlass.kiteasset", 0xA16E050100000005ULL,
             {"VSMain", "PSMain", "PSNormalMain", "PSReflectionMain", "PSSSSMain", "PSReflectionSSSMain"}}
        };

        std::ostringstream manifestJson;
        manifestJson << "{\n  \"backend\": \"" << BackendName(backend) << "\",\n  \"fixtures\": [\n";

        // 1) Open each fixture in Studio, compile on native backend, verify variants, dependency closure & 3D Preview
        MaterialGraphStudioPanel panel;
        panel.UseActiveDeviceTarget();
        panel.SetAutoCompile(false);
        panel.SetPreviewSize(128, 128);
        panel.SetPreviewMeshType(PreviewMeshType::Sphere);
        panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);

        std::set<std::string> fullDependencyClosure;
        for (size_t i = 0; i < specs.size(); ++i) {
            const auto& spec = specs[i];
            const auto diskPath = assetsRoot / PathFromUtf8(spec.AssetRelPath);
            std::string openErr;
            CHECK(panel.OpenDocument(diskPath, &openErr));
            const auto& doc = panel.Session().Document();
            CHECK(doc.Identity == spec.ExpectedUUID);
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            if (!panel.Diagnostics().empty()) {
                for (const auto& d : panel.Diagnostics()) {
                    std::cerr << spec.Name << " diag [" << d.Stage << "] " << d.Code << ": " << d.Message << "\n";
                }
            }
            CHECK(panel.Diagnostics().empty());
            const auto gen = panel.ActivePreviewGeneration();
            CHECK(gen != nullptr && gen->Native != nullptr);
            CHECK(gen->Native->VSBytecode.IsValid());
            CHECK(gen->Native->PSBytecode.IsValid());
            CHECK(gen->Native->NormalPSBytecode.IsValid());
            CHECK(gen->Native->ReflectionPSBytecode.IsValid());
            CHECK(gen->Native->SSSPSBytecode.IsValid());
            CHECK(gen->Native->ReflectionSSSPSBytecode.IsValid());
            CHECK(panel.RenderPreviewToTarget());
            const auto previewPx = ReadTextureRGBA8(panel.GetPreviewColorTexture(), 128, 128);
            CHECK(previewPx.size() == 128u * 128u * 4u);
            uint64_t lumaSum = 0;
            for (size_t p = 0; p < previewPx.size(); p += 4) {
                lumaSum += previewPx[p] + previewPx[p + 1] + previewPx[p + 2];
            }
            CHECK(lumaSum > 10000u);

            if (spec.Name == "SubsurfaceWax") {
                CHECK(panel.GetEffectivePreviewRenderSettings().EnableSubsurfaceScattering);
            } else if (spec.Name == "RefractiveGlass") {
                CHECK(panel.IsPreviewBackdropActive());
            }

            fullDependencyClosure.insert(spec.AssetRelPath);
            for (const auto& dep : gen->Resources.Dependencies) {
                CHECK(dep.Available);
                fullDependencyClosure.insert(dep.Path);
            }

            manifestJson << "    {\n"
                         << "      \"name\": \"" << spec.Name << "\",\n"
                         << "      \"path\": \"" << spec.AssetRelPath << "\",\n"
                         << "      \"uuid\": " << doc.Identity << ",\n"
                         << "      \"surfaceType\": \"" << doc.SurfaceType << "\",\n"
                         << "      \"parameters\": [";
            for (size_t p = 0; p < doc.Parameters.size(); ++p) {
                if (p > 0) manifestJson << ", ";
                manifestJson << "\"" << doc.Parameters[p].Name << "\"";
            }
            manifestJson << "],\n"
                         << "      \"variants\": [\"VSMain\", \"PSMain\", \"PSNormalMain\", \"PSReflectionMain\", \"PSSSSMain\", \"PSReflectionSSSMain\"],\n"
                         << "      \"dependencies\": [";
            for (size_t d = 0; d < gen->Resources.Dependencies.size(); ++d) {
                if (d > 0) manifestJson << ", ";
                manifestJson << "\"" << gen->Resources.Dependencies[d].Path << "\"";
            }
            manifestJson << "]\n    }" << (i + 1 < specs.size() ? "," : "") << "\n";
        }
        panel.Shutdown();
        manifestJson << "  ]\n}\n";
        const auto manifestPath = workspace / ("mat_acceptance_report_" + BackendName(backend) + ".json");
        {
            std::ofstream mf(manifestPath, std::ios::binary | std::ios::trunc);
            mf << manifestJson.str();
        }

        // 2) Load MAT_Reference.kitescene (loose), render and verify instance override differentiation + refraction
        const uint32_t W = 320, H = 180;
        PerspectiveCamera cam(45.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({0.0f, 0.0f, 6.2f});
        cam.SetRotation({0.0f, 0.0f, 0.0f});

        SceneRenderSettings renderSettings;
        renderSettings.EnableToneMapping = true;
        renderSettings.EnableShadows = false;
        renderSettings.EnableSkybox = true;
        renderSettings.EnableSubsurfaceScattering = true;
        renderSettings.MSAASamples = 1;

        auto loadSceneFromCurrentFS = [&](Scene& outScene) {
            SceneSerializer ser(&outScene);
            if (!ser.Deserialize("scenes/MAT_Reference.kitescene")) return false;
            for (auto e : outScene.GetRegistry().view<MeshInstance3D>()) {
                auto& mi = outScene.GetRegistry().get<MeshInstance3D>(e);
                if (mi.AssetPath == "builtin://sphere") mi.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                else if (mi.AssetPath == "builtin://cube") mi.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
            }
            return true;
        };

        auto looseScene = std::make_shared<Scene>();
        CHECK(loadSceneFromCurrentFS(*looseScene));
        {
            // Confirm scene instance override entity points to same CoatedPaint UUID as MAT_CoatedPaint
            uint64_t paintUUID = 0, overrideUUID = 0;
            for (auto e : looseScene->GetRegistry().view<TagComponent, MaterialComponent>()) {
                const auto& tag = looseScene->GetRegistry().get<TagComponent>(e).Tag;
                const auto& mat = looseScene->GetRegistry().get<MaterialComponent>(e);
                if (tag == "MAT_CoatedPaint") {
                    CHECK(mat.UseMaterialGraph);
                    paintUUID = static_cast<uint64_t>(mat.MaterialHandle);
                } else if (tag == "MAT_CoatedPaint_InstanceOverride") {
                    CHECK(mat.UseMaterialGraph);
                    CHECK(mat.GraphInstance.Overrides.contains("BaseColorTint"));
                    overrideUUID = static_cast<uint64_t>(mat.MaterialHandle);
                }
            }
            CHECK(paintUUID == 0xA16E050100000001ULL && overrideUUID == paintUUID);
        }

        ViewRequest req;
        req.Kind = RenderViewKind::Main;
        req.Width = W;
        req.Height = H;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings = renderSettings;
        req.Name = "MAT_E1_Loose";

        const auto looseRes = RenderService::Get().RenderView(*looseScene, req);
        CHECK(looseRes.Success);
        for (const auto& f : looseRes.Fallbacks) {
            CHECK(f.find("MG_") == std::string::npos);
            CHECK(f.find("CUSTOM_") == std::string::npos);
        }
        const auto loosePixels = ReadTextureRGBA8(RenderService::Get().GetDefaultMainColorTarget(), W, H);
        CHECK(loosePixels.size() == static_cast<size_t>(W) * H * 4u);

        // Verify left-top sphere (MAT_CoatedPaint crimson) vs middle-bottom sphere (MAT_CoatedPaint_InstanceOverride sapphire)
        auto samplePatchMean = [&](const std::vector<uint8_t>& px, uint32_t cx, uint32_t cy) -> std::array<double, 3> {
            double r = 0, g = 0, b = 0;
            uint32_t cnt = 0;
            for (uint32_t y = cy - 4; y <= cy + 4; ++y) {
                for (uint32_t x = cx - 4; x <= cx + 4; ++x) {
                    const size_t i = (static_cast<size_t>(y) * W + x) * 4u;
                    r += px[i]; g += px[i + 1]; b += px[i + 2]; ++cnt;
                }
            }
            return {r / cnt, g / cnt, b / cnt};
        };
        // MAT_CoatedPaint projects near left-top, InstanceOverride projects near middle-bottom
        const auto paintSample = samplePatchMean(loosePixels, 75, 55);
        const auto overrideSample = samplePatchMean(loosePixels, 160, 125);
        CHECK(paintSample[0] > paintSample[2] + 20.0);    // red > blue on crimson car paint
        CHECK(overrideSample[2] > overrideSample[0] + 20.0); // blue > red on overridden instance

        // 3) Cook package with AssetCooker, verify dependency closure inside Data.kitepak & cooked parity
        const auto cookDir = workspace / ("cook_" + BackendName(backend));
        std::filesystem::remove_all(cookDir);
        CookSettings cookSettings;
        cookSettings.ProjectPath = workProjDir / "MaterialGraphStudio.kiteproj";
        cookSettings.AssetDirectory = assetsRoot;
        cookSettings.OutputDirectory = cookDir;
        cookSettings.PackageName = "Data.kitepak";
        cookSettings.CopyExecutables = false;
        cookSettings.IncludeShaders = true;
        cookSettings.BakeMeshesToBinary = true;
        const auto cookRes = ProjectCooker::CookProject(cookSettings);
        CHECK(cookRes.Success && std::filesystem::exists(cookRes.PackagePath));

        {
            Package pkg;
            CHECK(pkg.Open(cookRes.PackagePath));
            CHECK(pkg.HasEntry("scenes/MAT_Reference.kitescene"));
            for (const auto& depPath : fullDependencyClosure) {
                CHECK(pkg.HasEntry(depPath));
            }
            pkg.Close();
        }

        // Render mounted Data.kitepak with empty loose asset directory
        const auto emptyLoose = workspace / ("empty_loose_" + BackendName(backend));
        std::filesystem::create_directories(emptyLoose);
        FileSystem::SetAssetDirectory(emptyLoose);
        AssetManager::Shutdown();
        AssetManager::Init(emptyLoose);
        CHECK(FileSystem::MountPackage(cookRes.PackagePath));
        {
            struct UnmountGuard { ~UnmountGuard() { FileSystem::UnmountPackage(); } } unmount;
            RenderService::Get().Shutdown();
            CHECK(RenderService::Get().Init());
            auto cookedScene = std::make_shared<Scene>();
            CHECK(loadSceneFromCurrentFS(*cookedScene));
            req.Name = "MAT_E1_Cooked";
            const auto cookedRes = RenderService::Get().RenderView(*cookedScene, req);
            CHECK(cookedRes.Success);
            const auto cookedPixels = ReadTextureRGBA8(RenderService::Get().GetDefaultMainColorTarget(), W, H);
            CHECK(cookedPixels.size() == loosePixels.size());
            uint8_t maxDiff = 0;
            for (size_t i = 0; i < cookedPixels.size(); ++i) {
                const uint8_t d = static_cast<uint8_t>(std::abs(int(cookedPixels[i]) - int(loosePixels[i])));
                if (d > maxDiff) maxDiff = d;
            }
            CHECK(maxDiff <= 2);
        }

        // 4) Negative package fixtures:
        //    (a) Missing referenced texture (textures/coat_mask.tga omitted with fallback: Error -> MG_TEXTURE_MISSING)
        const auto writeFilteredPackage = [&](const std::filesystem::path& outPak, const std::string& omittedRel) {
            PackageWriter writer;
            if (!writer.Begin(outPak)) return false;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(assetsRoot)) {
                if (!entry.is_regular_file()) continue;
                const auto rel = PathToUtf8(std::filesystem::relative(entry.path(), assetsRoot));
                if (rel == omittedRel) continue;
                std::uint64_t embeddedId = 0;
                FileSystem::ReadFileIdentity(entry.path(), embeddedId);
                if (!writer.AddFile(rel, entry.path(), UUID(embeddedId), 0)) return false;
            }
            return writer.Finish();
        };

        const auto negMissingTexPak = workspace / ("neg_missing_tex_" + BackendName(backend) + ".kitepak");
        CHECK(writeFilteredPackage(negMissingTexPak, "textures/coat_mask.tga"));
        CHECK(FileSystem::MountPackage(negMissingTexPak));
        {
            struct UnmountGuard { ~UnmountGuard() { FileSystem::UnmountPackage(); } } unmount;
            RenderService::Get().Shutdown();
            CHECK(RenderService::Get().Init());
            auto negScene = std::make_shared<Scene>();
            CHECK(loadSceneFromCurrentFS(*negScene));
            req.Name = "MAT_E1_NegMissingTex";
            const auto negRes = RenderService::Get().RenderView(*negScene, req);
            CHECK(negRes.Success && negRes.UsedFallback);
            bool sawMissingTex = false;
            for (const auto& f : negRes.Fallbacks) {
                if (f.find("MG_TEXTURE_MISSING") != std::string::npos || f.find("coat_mask.tga") != std::string::npos) {
                    sawMissingTex = true;
                }
            }
            CHECK(sawMissingTex);
        }

        //    (b) Missing referenced graph asset (materials/M_SheenCloth.kiteasset omitted)
        const auto negMissingGraphPak = workspace / ("neg_missing_graph_" + BackendName(backend) + ".kitepak");
        CHECK(writeFilteredPackage(negMissingGraphPak, "materials/M_SheenCloth.kiteasset"));
        CHECK(FileSystem::MountPackage(negMissingGraphPak));
        {
            struct UnmountGuard { ~UnmountGuard() { FileSystem::UnmountPackage(); } } unmount;
            RenderService::Get().Shutdown();
            CHECK(RenderService::Get().Init());
            auto negScene = std::make_shared<Scene>();
            CHECK(loadSceneFromCurrentFS(*negScene));
            req.Name = "MAT_E1_NegMissingGraph";
            const auto negRes = RenderService::Get().RenderView(*negScene, req);
            CHECK(negRes.Success && negRes.UsedFallback);
            bool sawMissingGraph = false;
            for (const auto& f : negRes.Fallbacks) {
                if (f.find("M_SheenCloth.kiteasset") != std::string::npos || f.find("does not exist") != std::string::npos) {
                    sawMissingGraph = true;
                }
            }
            CHECK(sawMissingGraph);
        }

        AssetManager::Shutdown();
        runtimeGuard.Active = false;
        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        CHECK(RHIDevice::Get().Shutdown());
        CHECK(GetRHIValidationErrorCount() == validationBaseline);
        return true;
    }
}

int main(int argc, char** argv) {
    const auto launchCwd = std::filesystem::current_path();
    Kite::Tests::InitializeWorkspace();
    Kite::Log::Init();
    Kite::JobSystem::Init(4);
    struct StopJobs { ~StopJobs() { Kite::JobSystem::Shutdown(); } } stopJobs;

    auto resolveCliPath = [&](const char* raw) {
        std::filesystem::path p = std::filesystem::u8path(raw);
        return p.is_absolute() ? p : (launchCwd / p).lexically_normal();
    };

    if (argc >= 2 && std::string_view(argv[1]) == "--write-fixtures") {
        const std::filesystem::path targetDir = (argc >= 3)
            ? resolveCliPath(argv[2])
            : std::filesystem::path(KITE_MATERIAL_GRAPH_FIXTURES_DIR);
        const bool ok = AuthorStudioFixtures(targetDir);
        std::cout << (ok ? "PASS wrote MaterialGraphStudio fixtures to " : "FAIL writing fixtures to ")
                  << targetDir.string() << "\n";
        return ok ? 0 : 1;
    }

    if (argc < 2) {
        std::cerr << "Usage: KiteMaterialGraphAcceptanceTests <dx12|vulkan|--write-fixtures> [fixtures_dir] [workspace_dir]\n";
        return 2;
    }
    const std::string mode = argv[1];
    RHIType backend = RHIType::Direct3D12;
    if (mode == "vulkan" || mode == "vk") backend = RHIType::Vulkan;
    else if (mode != "dx12" && mode != "d3d12") {
        std::cerr << "Unknown backend: " << mode << "\n";
        return 2;
    }

    const std::filesystem::path fixturesDir = (argc >= 3)
        ? resolveCliPath(argv[2])
        : std::filesystem::path(KITE_MATERIAL_GRAPH_FIXTURES_DIR);
    const std::filesystem::path workspace = (argc >= 4)
        ? resolveCliPath(argv[3])
        : (std::filesystem::path(KITE_TEST_WORKSPACE_DIR) / "MaterialGraphAcceptance" /
           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(workspace);

    const bool ok = RunAcceptanceSuite(backend, fixturesDir, workspace);
    std::cout << (ok ? "PASS MAT-E1 acceptance (" : "FAIL MAT-E1 acceptance (")
              << BackendName(backend) << ")\n";
    return ok ? 0 : 1;
}
