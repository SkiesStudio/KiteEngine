#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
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
#include <Kite/MaterialInstanceEditorPanel.hpp>
#endif

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    Kite::MaterialValue MakeVal(Kite::MaterialValueType type, std::initializer_list<float> vals) {
        Kite::MaterialValue v{};
        v.Type = type;
        v.Components.assign(vals.begin(), vals.end());
        return v;
    }

    bool WriteSolidTGA(const std::filesystem::path& path, uint32_t width, uint32_t height,
                       uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;

        uint8_t header[18]{};
        header[2] = 2u; // Uncompressed true-color
        header[12] = static_cast<uint8_t>(width & 0xFFu);
        header[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        header[14] = static_cast<uint8_t>(height & 0xFFu);
        header[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        header[16] = 32u; // BGRA32
        header[17] = 8u;
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        const uint8_t bgra[4] = { b, g, r, a };
        for (uint32_t i = 0; i < width * height; ++i) {
            out.write(reinterpret_cast<const char*>(bgra), sizeof(bgra));
        }
        return out.good();
    }

    template <typename PixelT>
    bool ReadbackTexturePixels(Kite::RHI::RHIDevice& device,
                               const Kite::RHI::RHITexture& tex,
                               Kite::RHI::RHIResourceLayout currentLayout,
                               std::vector<PixelT>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t byteSize = rowPitch * h;

        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M36InstReadback";
        RHIBuffer rb;
        if (!rb.Init(rbDesc)) return false;

        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return false;
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        }
        cmd.End();
        if (!cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const PixelT*>(rb.Map());
        if (!mapped) return false;
        outPixels.assign(mapped, mapped + (static_cast<size_t>(w) * h));
        rb.Unmap();
        return true;
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using namespace Kite::RHI;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT: return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::SHADER_RESOURCE: return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE: return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION: return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT: return RHIResourceLayout::Present;
            default: return RHIResourceLayout::Undefined;
        }
    }

    double ComputeImagePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        const size_t n = a.size();
        for (size_t i = 0; i < n; ++i) {
            for (int c = 0; c < 3; ++c) {
                const double va = static_cast<double>((a[i] >> (c * 8)) & 0xFFu) / 255.0;
                const double vb = static_cast<double>((b[i] >> (c * 8)) & 0xFFu) / 255.0;
                const double d = va - vb;
                mse += d * d;
            }
        }
        mse /= static_cast<double>(n * 3u);
        if (mse <= 1e-10) return 99.0;
        return 10.0 * std::log10(1.0 / mse);
    }

    std::array<uint8_t, 4> SampleCenterBoxAvg(const std::vector<uint32_t>& pixels, uint32_t imgW, uint32_t imgH,
                                              uint32_t cx, uint32_t cy, uint32_t halfBox = 2u) {
        uint32_t sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
        const uint32_t x0 = (cx > halfBox) ? (cx - halfBox) : 0u;
        const uint32_t y0 = (cy > halfBox) ? (cy - halfBox) : 0u;
        const uint32_t x1 = std::min(imgW - 1u, cx + halfBox);
        const uint32_t y1 = std::min(imgH - 1u, cy + halfBox);
        for (uint32_t y = y0; y <= y1; ++y) {
            for (uint32_t x = x0; x <= x1; ++x) {
                const uint32_t px = pixels[static_cast<size_t>(y) * imgW + x];
                sumR += (px & 0xFFu);
                sumG += ((px >> 8u) & 0xFFu);
                sumB += ((px >> 16u) & 0xFFu);
                sumA += ((px >> 24u) & 0xFFu);
                ++count;
            }
        }
        if (count == 0u) return { 0u, 0u, 0u, 0u };
        return {
            static_cast<uint8_t>(sumR / count),
            static_cast<uint8_t>(sumG / count),
            static_cast<uint8_t>(sumB / count),
            static_cast<uint8_t>(sumA / count)
        };
    }

    Kite::MaterialGraphDocument BuildMasterMaterialWithSwitchAndTexture(const std::string& defaultAlbedoPath,
                                                                        const std::string& detailTexPath) {
        using namespace Kite;
        using Type = MaterialValueType;

        MaterialGraphDocument doc = MaterialGraph::Create("M36InstanceMaster");
        doc.Identity = 360101ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.Parameters.clear();
        doc.Parameters.push_back({ "TintColor", MakeVal(Type::Float3, { 1.0f, 1.0f, 1.0f }) });
        doc.Parameters.push_back({ "RoughnessVal", MakeVal(Type::Float, { 0.45f }) });
        doc.Parameters.push_back({ "MetallicVal", MakeVal(Type::Float, { 0.0f }) });

        // Keep PBRMasterOutput (id=1), clear extra nodes/connections for deterministic graph
        doc.Nodes.erase(std::remove_if(doc.Nodes.begin(), doc.Nodes.end(),
            [](const MaterialGraphNode& n) { return n.ID != 1u; }), doc.Nodes.end());
        doc.Connections.clear();

        // id=2 UV0
        {
            MaterialGraphNode n{};
            n.ID = 2u;
            n.Type = "InputUV";
            n.Outputs.push_back({ "uv", Type::Float2, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=3 TextureParameter2D AlbedoMap
        {
            MaterialGraphNode n{};
            n.ID = 3u;
            n.Type = "TextureParameter2D";
            n.Properties.push_back({ "parameterName", std::string("AlbedoMap") });
            n.Properties.push_back({ "texturePath", defaultAlbedoPath });
            n.Properties.push_back({ "colorSpace", std::string("sRGB") });
            n.Properties.push_back({ "sampler", std::string("LinearRepeat") });
            n.Properties.push_back({ "fallback", std::string("White") });
            n.Inputs.push_back({ "uv", Type::Float2, MakeVal(Type::Float2, { 0.5f, 0.5f }) });
            n.Outputs.push_back({ "rgba", Type::Float4, {} });
            n.Outputs.push_back({ "rgb", Type::Float3, {} });
            n.Outputs.push_back({ "a", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=4 ParameterRef TintColor
        {
            MaterialGraphNode n{};
            n.ID = 4u;
            n.Type = "ParameterRef";
            n.Attributes.push_back({ "parameter", std::string("TintColor") });
            n.Outputs.push_back({ "value", Type::Float3, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=5 Multiply Albedo * TintColor
        {
            MaterialGraphNode n{};
            n.ID = 5u;
            n.Type = "Multiply";
            n.Inputs.push_back({ "a", Type::Float3, MakeVal(Type::Float3, { 1.0f, 1.0f, 1.0f }) });
            n.Inputs.push_back({ "b", Type::Float3, MakeVal(Type::Float3, { 1.0f, 1.0f, 1.0f }) });
            n.Outputs.push_back({ "result", Type::Float3, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=6 StaticSwitch UseAltColor (default false -> pass Albedo*Tint, true -> DetailMap green tint)
        {
            MaterialGraphNode n{};
            n.ID = 6u;
            n.Type = "StaticSwitch";
            n.Properties.push_back({ "name", std::string("UseAltColor") });
            n.Properties.push_back({ "defaultValue", false });
            n.Inputs.push_back({ "true", Type::Float3, MakeVal(Type::Float3, { 0.05f, 0.95f, 0.10f }) });
            n.Inputs.push_back({ "false", Type::Float3, MakeVal(Type::Float3, { 1.0f, 1.0f, 1.0f }) });
            n.Outputs.push_back({ "result", Type::Float3, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=7 ParameterRef RoughnessVal
        {
            MaterialGraphNode n{};
            n.ID = 7u;
            n.Type = "ParameterRef";
            n.Attributes.push_back({ "parameter", std::string("RoughnessVal") });
            n.Outputs.push_back({ "value", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=8 ParameterRef MetallicVal
        {
            MaterialGraphNode n{};
            n.ID = 8u;
            n.Type = "ParameterRef";
            n.Attributes.push_back({ "parameter", std::string("MetallicVal") });
            n.Outputs.push_back({ "value", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }
        // id=9 TextureParameter2D DetailMap (connected to true branch of StaticSwitch so pruning test works)
        {
            MaterialGraphNode n{};
            n.ID = 9u;
            n.Type = "TextureParameter2D";
            n.Properties.push_back({ "parameterName", std::string("DetailMap") });
            n.Properties.push_back({ "texturePath", detailTexPath });
            n.Properties.push_back({ "colorSpace", std::string("sRGB") });
            n.Properties.push_back({ "sampler", std::string("LinearRepeat") });
            n.Properties.push_back({ "fallback", std::string("White") });
            n.Inputs.push_back({ "uv", Type::Float2, MakeVal(Type::Float2, { 0.5f, 0.5f }) });
            n.Outputs.push_back({ "rgba", Type::Float4, {} });
            n.Outputs.push_back({ "rgb", Type::Float3, {} });
            n.Outputs.push_back({ "a", Type::Float, {} });
            doc.Nodes.push_back(std::move(n));
        }

        doc.Connections.push_back({ { 2u, "uv" }, { 3u, "uv" } });
        doc.Connections.push_back({ { 2u, "uv" }, { 9u, "uv" } });
        doc.Connections.push_back({ { 3u, "rgb" }, { 5u, "a" } });
        doc.Connections.push_back({ { 4u, "value" }, { 5u, "b" } });
        doc.Connections.push_back({ { 5u, "result" }, { 6u, "false" } });
        doc.Connections.push_back({ { 9u, "rgb" }, { 6u, "true" } });
        doc.Connections.push_back({ { 6u, "result" }, { 1u, "BaseColor" } });
        doc.Connections.push_back({ { 7u, "value" }, { 1u, "Roughness" } });
        doc.Connections.push_back({ { 8u, "value" }, { 1u, "Metallic" } });
        return doc;
    }

    bool TestMaterialInstanceCPUContracts() {
        using namespace Kite;
        bool ok = true;

        std::error_code ec;
        const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec) / "kite_m36_inst_cpu";
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot, ec);
        struct DirGuard {
            std::filesystem::path Dir;
            std::filesystem::path PrevAssetDir;
            explicit DirGuard(std::filesystem::path d)
                : Dir(std::move(d)), PrevAssetDir(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(Dir);
            }
            ~DirGuard() {
                FileSystem::SetAssetDirectory(PrevAssetDir);
                std::error_code e;
                std::filesystem::remove_all(Dir, e);
            }
        } dirGuard{ tempRoot };

        const MaterialGraphDocument master = BuildMasterMaterialWithSwitchAndTexture("textures/default.tga", "textures/detail_green.tga");
        const auto masterPath = tempRoot / "M_Master.kitemat";
        MaterialGraphDiagnostic saveDiag{};
        const bool savedMasterCpu = MaterialGraph::Save(masterPath, master, &saveDiag);
        ok &= Check(savedMasterCpu,
                    "Save master .kitemat must succeed: " + saveDiag.Code + " " + saveDiag.Message + " node=" + std::to_string(saveDiag.NodeID) + " field=" + saveDiag.Field);

        // 1. DSL Codec round-trip + Save/Load
        MaterialInstanceDocument d0 = MaterialInstanceCodec::Create("MI_Base", "M_Master.kitemat", master.Identity);
        d0.Identity = 9001ull;
        d0.ScalarOverrides["RoughnessVal"] = MakeVal(MaterialValueType::Float, { 0.25f });
        d0.ScalarOverrides["TintColor"] = MakeVal(MaterialValueType::Float3, { 0.8f, 0.2f, 0.1f });
        d0.TextureOverrides["AlbedoMap"] = "textures/red.tga";
        d0.StaticSwitchOverrides["UseAltColor"] = false;

        const std::string serialized = MaterialInstanceCodec::Serialize(d0);
        MaterialInstanceDocument parsed{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialInstanceCodec::Parse(serialized, parsed, &diag),
                    "MaterialInstanceCodec::Parse round-trip must succeed: " + diag.Message);
        ok &= Check(parsed == d0, "Parsed MaterialInstanceDocument must match original");

        const auto miBasePath = tempRoot / "MI_Base.kitematinst";
        ok &= Check(MaterialInstanceCodec::Save(miBasePath, d0), "Save MI_Base.kitematinst must succeed");
        MaterialInstanceDocument loaded{};
        ok &= Check(MaterialInstanceCodec::Load(miBasePath, loaded, &diag) && loaded == d0,
                    "Load MI_Base.kitematinst must match original");

        // 2. 3-level hierarchy: Master -> MI_Base -> MI_Child -> MI_Leaf
        MaterialInstanceDocument child = MaterialInstanceCodec::Create("MI_Child", "MI_Base.kitematinst", 9001ull);
        child.Identity = 9002ull;
        child.ScalarOverrides["MetallicVal"] = MakeVal(MaterialValueType::Float, { 0.9f });
        child.StaticSwitchOverrides["UseAltColor"] = true;
        ok &= Check(MaterialInstanceCodec::Save(tempRoot / "MI_Child.kitematinst", child), "Save MI_Child");

        MaterialInstanceDocument leaf = MaterialInstanceCodec::Create("MI_Leaf", "MI_Child.kitematinst", 9002ull);
        leaf.Identity = 9003ull;
        leaf.ScalarOverrides["RoughnessVal"] = MakeVal(MaterialValueType::Float, { 0.12f }); // overrides MI_Base's 0.25
        leaf.TextureOverrides["DetailMap"] = "textures/leaf_detail.tga"; // keeps AlbedoMap=red from MI_Base
        ok &= Check(MaterialInstanceCodec::Save(tempRoot / "MI_Leaf.kitematinst", leaf), "Save MI_Leaf");

        std::unordered_map<std::string, MaterialInstanceLoadedAsset> memRegistry;
        auto makeGraphEntry = [&](const std::string& p, uint64_t uuid, const MaterialGraphDocument& g) {
            MaterialInstanceLoadedAsset a{};
            a.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
            a.CanonicalPath = p;
            a.IdentityUUID = uuid;
            a.Graph = g;
            memRegistry[p] = std::move(a);
        };
        auto makeInstEntry = [&](const std::string& p, const MaterialInstanceDocument& inst) {
            MaterialInstanceLoadedAsset a{};
            a.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
            a.CanonicalPath = p;
            a.IdentityUUID = inst.Identity;
            a.Instance = inst;
            memRegistry[p] = std::move(a);
        };
        makeGraphEntry("M_Master.kitemat", master.Identity, master);
        makeInstEntry("MI_Base.kitematinst", d0);
        makeInstEntry("MI_Child.kitematinst", child);
        makeInstEntry("MI_Leaf.kitematinst", leaf);

        auto lookup = [&](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
            auto it = memRegistry.find(std::string(assetPath));
            if (it != memRegistry.end()) return it->second;
            if (assetUUID != 0) {
                for (const auto& [k, v] : memRegistry) {
                    if (v.IdentityUUID == assetUUID) return v;
                }
            }
            return {};
        };

        ResolvedMaterialInstance resolved{};
        ok &= Check(MaterialInstanceResolver::Resolve(leaf, "MI_Leaf.kitematinst", lookup, resolved, &diag),
                    "3-level MaterialInstance inheritance must resolve: " + diag.Message);
        ok &= Check(resolved.RootMasterPath == "M_Master.kitemat" && resolved.ParentChainPaths.size() == 4u,
                    "Resolved chain must end at Master with length 4 (Leaf -> Child -> Base -> Master)");
        ok &= Check(std::abs(resolved.EffectiveScalarOverrides["RoughnessVal"].Components[0] - 0.12f) < 1e-5f,
                    "Leaf scalar override must win over parent");
        ok &= Check(std::abs(resolved.EffectiveScalarOverrides["MetallicVal"].Components[0] - 0.9f) < 1e-5f,
                    "Child scalar override must propagate to Leaf");
        ok &= Check(resolved.EffectiveTextureOverrides["AlbedoMap"] == "textures/red.tga" &&
                    resolved.EffectiveTextureOverrides["DetailMap"] == "textures/leaf_detail.tga",
                    "Parent & Leaf texture overrides must merge cleanly");
        ok &= Check(resolved.EffectiveStaticSwitchOverrides["UseAltColor"] == true &&
                    resolved.PermutationKey == "UseAltColor=1",
                    "Child StaticSwitch override must propagate and yield canonical PermutationKey");

        // Setting StaticSwitch back to master default must normalize PermutationKey to empty
        MaterialInstanceDocument resetSwitch = MaterialInstanceCodec::Create("MI_ResetSwitch", "MI_Child.kitematinst", 9002ull);
        resetSwitch.StaticSwitchOverrides["UseAltColor"] = false;
        ResolvedMaterialInstance resolvedReset{};
        ok &= Check(MaterialInstanceResolver::Resolve(resetSwitch, "MI_ResetSwitch.kitematinst", lookup, resolvedReset, &diag),
                    "Reset switch child must resolve");
        ok &= Check(resolvedReset.PermutationKey.empty(),
                    "StaticSwitch reset to master default must normalize PermutationKey to empty string");

        // 3. Cycle detection -> MG_INSTANCE_CYCLE
        MaterialInstanceDocument cycA = MaterialInstanceCodec::Create("MI_CycA", "MI_CycB.kitematinst");
        MaterialInstanceDocument cycB = MaterialInstanceCodec::Create("MI_CycB", "MI_CycA.kitematinst");
        makeInstEntry("MI_CycA.kitematinst", cycA);
        makeInstEntry("MI_CycB.kitematinst", cycB);
        ok &= Check(!MaterialInstanceResolver::Resolve(cycA, "MI_CycA.kitematinst", lookup, resolved, &diag) &&
                    diag.Code == "MG_INSTANCE_CYCLE",
                    "Cyclic MaterialInstance chain must fail with MG_INSTANCE_CYCLE");

        // 4. Depth limit (> 16) -> MG_INSTANCE_DEPTH_EXCEEDED
        for (int i = 0; i < 18; ++i) {
            std::string parent = (i == 0) ? "M_Master.kitemat" : ("MI_Deep_" + std::to_string(i - 1) + ".kitematinst");
            auto d = MaterialInstanceCodec::Create("MI_Deep_" + std::to_string(i), parent);
            makeInstEntry("MI_Deep_" + std::to_string(i) + ".kitematinst", d);
        }
        const auto& deepLeaf = memRegistry["MI_Deep_17.kitematinst"].Instance;
        ok &= Check(!MaterialInstanceResolver::Resolve(deepLeaf, "MI_Deep_17.kitematinst", lookup, resolved, &diag) &&
                    diag.Code == "MG_INSTANCE_DEPTH_EXCEEDED",
                    "Depth > 16 inheritance chain must fail with MG_INSTANCE_DEPTH_EXCEEDED");

        // 5. Missing parent -> MG_INSTANCE_MISSING_PARENT
        MaterialInstanceDocument orphan = MaterialInstanceCodec::Create("MI_Orphan", "NonExistentParent.kitemat");
        ok &= Check(!MaterialInstanceResolver::Resolve(orphan, "MI_Orphan.kitematinst", lookup, resolved, &diag) &&
                    diag.Code == "MG_INSTANCE_MISSING_PARENT",
                    "Missing parent must fail with MG_INSTANCE_MISSING_PARENT");

        // 6. Invalid parent -> MG_INSTANCE_INVALID_PARENT
        MaterialInstanceLoadedAsset badParent{};
        badParent.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
        badParent.CanonicalPath = "Corrupt.kitemat";
        badParent.ErrorMessage = "Corrupt asset";
        memRegistry["Corrupt.kitemat"] = badParent;
        MaterialInstanceDocument badRef = MaterialInstanceCodec::Create("MI_BadRef", "Corrupt.kitemat");
        ok &= Check(!MaterialInstanceResolver::Resolve(badRef, "MI_BadRef.kitematinst", lookup, resolved, &diag) &&
                    diag.Code == "MG_INSTANCE_INVALID_PARENT",
                    "Invalid parent must fail with MG_INSTANCE_INVALID_PARENT");

        // 7. Scalar type mismatch -> MG_INSTANCE_TYPE_MISMATCH
        MaterialInstanceDocument mismatch = MaterialInstanceCodec::Create("MI_TypeMismatch", "M_Master.kitemat");
        mismatch.ScalarOverrides["RoughnessVal"] = MakeVal(MaterialValueType::Float3, { 1.0f, 0.0f, 0.0f });
        ok &= Check(!MaterialInstanceResolver::Resolve(mismatch, "MI_TypeMismatch.kitematinst", lookup, resolved, &diag) &&
                    diag.Code == "MG_INSTANCE_TYPE_MISMATCH",
                    "Scalar override type mismatch must fail with MG_INSTANCE_TYPE_MISMATCH");

#ifdef KITE_HAS_EDITOR_UI
        // 8. Editor MaterialInstanceEditorPanel Undo / Redo / ResetAllToParent / Save
        {
            MaterialInstanceEditorPanel panel;
            ok &= Check(panel.OpenFile(miBasePath) && panel.IsLoaded() && panel.IsResolvedValid(),
                        "MaterialInstanceEditorPanel::OpenFile must load and resolve MI_Base.kitematinst");
            ok &= Check(!panel.IsDirty() && !panel.CanUndo() && !panel.CanRedo(),
                        "Freshly opened panel must be clean with empty Undo/Redo stacks");

            ok &= Check(panel.SetScalarOverride("RoughnessVal", MakeVal(MaterialValueType::Float, { 0.88f })),
                        "SetScalarOverride must succeed");
            ok &= Check(panel.SetTextureOverride("DetailMap", "textures/detail_override.tga"),
                        "SetTextureOverride must succeed");
            ok &= Check(panel.SetStaticSwitchOverride("UseAltColor", true),
                        "SetStaticSwitchOverride must succeed");
            ok &= Check(panel.IsDirty() && panel.CanUndo(), "Panel must be dirty & undoable after edits");
            ok &= Check(panel.Resolved().PermutationKey == "UseAltColor=1",
                        "Editor panel must re-resolve PermutationKey live after StaticSwitch edit");

            ok &= Check(panel.Undo() && !panel.Document().StaticSwitchOverrides.at("UseAltColor"),
                        "Undo must revert StaticSwitch edit");
            ok &= Check(panel.Redo() && panel.Document().StaticSwitchOverrides.at("UseAltColor"),
                        "Redo must reapply StaticSwitch edit");

            ok &= Check(panel.ResetAllToParent() && panel.Document().ScalarOverrides.empty() &&
                        panel.Document().TextureOverrides.empty() && panel.Document().StaticSwitchOverrides.empty(),
                        "ResetAllToParent must clear all overrides");
            ok &= Check(panel.Undo(), "ResetAllToParent itself must be undoable");

            std::string saveErr;
            ok &= Check(panel.Save(&saveErr) && !panel.IsDirty(),
                        "MaterialInstanceEditorPanel::Save must persist cleanly: " + saveErr);
            MaterialInstanceDocument reloaded{};
            ok &= Check(MaterialInstanceCodec::Load(miBasePath, reloaded) &&
                        reloaded.TextureOverrides["DetailMap"] == "textures/detail_override.tga",
                        "Reloaded file must reflect saved panel edits");
        }
#endif

        return ok;
    }

    bool RunBackendMaterialInstanceTests(Kite::RHI::RHIType backend) {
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
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping backend GPU checks.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        struct CleanupGuard {
            ~CleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } guard;

        std::error_code ec;
        const std::filesystem::path tempRoot =
            std::filesystem::temp_directory_path(ec) / ("kite_m36_inst_gpu_" + std::string(tag));
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot / "textures", ec);
        std::filesystem::create_directories(tempRoot / "materials", ec);

        struct EnvGuard {
            std::filesystem::path TempDir;
            std::filesystem::path PrevAssetDir;
            explicit EnvGuard(std::filesystem::path dir)
                : TempDir(std::move(dir)), PrevAssetDir(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(TempDir);
            }
            ~EnvGuard() {
                FileSystem::SetAssetDirectory(PrevAssetDir);
                std::error_code e;
                std::filesystem::remove_all(TempDir, e);
            }
        } envGuard(tempRoot);

        bool ok = true;
        ok &= Check(WriteSolidTGA(tempRoot / "textures/default_gray.tga", 4, 4, 180, 180, 180, 255), "Write default_gray.tga");
        ok &= Check(WriteSolidTGA(tempRoot / "textures/albedo_red.tga", 4, 4, 240, 24, 24, 255), "Write albedo_red.tga");
        ok &= Check(WriteSolidTGA(tempRoot / "textures/albedo_blue.tga", 4, 4, 24, 48, 245, 255), "Write albedo_blue.tga");
        ok &= Check(WriteSolidTGA(tempRoot / "textures/detail_green.tga", 4, 4, 24, 240, 40, 255), "Write detail_green.tga");

        const MaterialGraphDocument masterDoc =
            BuildMasterMaterialWithSwitchAndTexture("textures/default_gray.tga", "textures/detail_green.tga");
        const std::string masterRelPath = "materials/M_InstanceMaster.kitemat";
        MaterialGraphDiagnostic saveMasterDiag{};
        const bool savedMasterGpu = MaterialGraph::Save(tempRoot / masterRelPath, masterDoc, &saveMasterDiag);
        ok &= Check(savedMasterGpu,
                    "Save M_InstanceMaster.kitemat: " + saveMasterDiag.Code + " " + saveMasterDiag.Message + " node=" + std::to_string(saveMasterDiag.NodeID) + " field=" + saveMasterDiag.Field);

        // Create 50 distinct MaterialInstance files referencing the single Master
        constexpr uint32_t kInstanceCount = 50u;
        std::vector<ResolvedMaterialInstance> resolved50(kInstanceCount);
        for (uint32_t i = 0; i < kInstanceCount; ++i) {
            MaterialInstanceDocument inst = MaterialInstanceCodec::Create(
                "MI_Variant_" + std::to_string(i), masterRelPath, masterDoc.Identity);
            inst.Identity = 361000ull + i;
            // Alternate red/blue texture overrides & vary TintColor smoothly
            inst.TextureOverrides["AlbedoMap"] = (i % 2u == 0u) ? "textures/albedo_red.tga" : "textures/albedo_blue.tga";
            const float tintScale = 0.55f + 0.45f * (static_cast<float>(i % 10u) / 9.0f);
            inst.ScalarOverrides["TintColor"] = MakeVal(MaterialValueType::Float3, { tintScale, tintScale, tintScale });
            inst.ScalarOverrides["RoughnessVal"] = MakeVal(MaterialValueType::Float, { 0.3f + 0.01f * static_cast<float>(i) });
            const std::filesystem::path instPath = tempRoot / ("materials/MI_Variant_" + std::to_string(i) + ".kitematinst");
            ok &= Check(MaterialInstanceCodec::Save(instPath, inst), "Save MI_Variant");
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialInstanceResolver::ResolveFromPath(instPath, resolved50[i], &diag),
                        "ResolveFromPath MI_Variant must succeed: " + diag.Message);
        }

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
        }
        renderer.GetCustomProgramCache().ResetMaterialGraphCompileTelemetry();

        constexpr uint32_t kW = 320u;
        constexpr uint32_t kH = 160u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M36InstCol");
        colDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M36InstDep"))) {
            return false;
        }

        auto cube = RHI::RHIMesh::CreateCube(0.45f);
        if (!cube) return false;
        auto cubeView = cube->CaptureView();

        // Populate 50 instances on a 10x5 orthographic grid via RenderWorld
        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 8.0f });
        cam.SetPerspective(50.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 100.0f);

        SceneRenderSettings settings{};
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableTAA = false;
        settings.EnableFXAA = false;
        settings.EnableToneMapping = false;

        auto populateLight = [](RenderWorld& world) {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.15f, 0.3f, 0.94f));
            sun.Color = { 1.0f, 1.0f, 1.0f };
            sun.Intensity = 2.6f;
            sun.AmbientIntensity = 0.65f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;
        };

        auto projectPixel = [&](const glm::vec3& pos) -> std::pair<uint32_t, uint32_t> {
            const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(pos, 1.0f);
            const float u = (clip.x / std::max(clip.w, 1e-6f)) * 0.5f + 0.5f;
            const float v = 0.5f - (clip.y / std::max(clip.w, 1e-6f)) * 0.5f;
            return {
                static_cast<uint32_t>(std::clamp(u * kW, 0.0f, static_cast<float>(kW - 1u))),
                static_cast<uint32_t>(std::clamp(v * kH, 0.0f, static_cast<float>(kH - 1u)))
            };
        };

        // Place instances 0 (red) and 1 (blue) well separated near center-left & center-right, others around them
        std::array<glm::vec3, kInstanceCount> positions{};
        for (uint32_t i = 0; i < kInstanceCount; ++i) {
            const uint32_t colIdx = i % 10u;
            const uint32_t rowIdx = i / 10u;
            const float x = (static_cast<float>(colIdx) - 4.5f) * 0.62f;
            const float y = (2.0f - static_cast<float>(rowIdx)) * 0.62f;
            positions[i] = { x, y, 0.0f };
        }

        RenderWorld world50{};
        populateLight(world50);
        for (uint32_t i = 0; i < kInstanceCount; ++i) {
            RenderMeshInstance inst{};
            inst.EntityID = 1000u + i;
            inst.StableUUID = 100000ull + i;
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), positions[i]);
            inst.PrevWorldTransform = inst.WorldTransform;
            RenderMeshRecord meshRec{};
            meshRec.NativeMesh = cube;
            meshRec.NativeView = cubeView;
            RenderMaterialRecord matRec{};
            matRec.UseMaterialGraph = true;
            matRec.MaterialPath = resolved50[i].RootMasterPath;
            matRec.MaterialInstancePath = resolved50[i].InstancePath;
            matRec.GraphPermutationKey = resolved50[i].PermutationKey;
            for (const auto& [pname, val] : resolved50[i].EffectiveScalarOverrides) {
                RenderGraphOverride ov{};
                ov.Name = pname;
                ov.Type = static_cast<RenderGraphOverrideType>(val.Type);
                for (size_t k = 0; k < std::min<size_t>(4u, val.Components.size()); ++k) {
                    ov.Value[k] = val.Components[k];
                }
                matRec.GraphOverrides.push_back(std::move(ov));
            }
            for (const auto& [pname, texPath] : resolved50[i].EffectiveTextureOverrides) {
                matRec.GraphTextureOverrides.push_back({ pname, texPath, 0ull });
            }
            world50.EmplaceMeshInstance(inst, meshRec, matRec);
        }

        auto renderAndRead = [&](const RenderWorld& w, GeometryVisibilityMode mode, std::vector<uint32_t>& outPx) -> bool {
            settings.GeometryRouteMode = mode;
            renderer.RenderWorldView(w, cam, &col, &dep, settings, nullptr, {}, true);
            renderer.RenderWorldView(w, cam, &col, &dep, settings, nullptr, {}, false);
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease
                ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            const RHI::RHIResourceLayout curLayout = state.has_value()
                ? FromNRILayout(state->layout)
                : RHI::RHIResourceLayout::ShaderResource;
            return ReadbackTexturePixels(device, col, curLayout, outPx);
        };

        std::vector<uint32_t> fwd50, vis50;
        ok &= Check(renderAndRead(world50, GeometryVisibilityMode::CPUForward, fwd50),
                    std::string(tag) + ": 50 MaterialInstances CPUForward render must succeed");
        const uint64_t compilesAfterFwd = renderer.GetCustomProgramCache().GetMaterialGraphCompileCount();
        ok &= Check(compilesAfterFwd == 1ull,
                    std::string(tag) + ": 50 instances sharing 1 Master must compile Master once (count=" +
                        std::to_string(compilesAfterFwd) + ")");

        // Warm-up VisibilityIndexed, record PSO cache size, render again, ensure 0 PSO churn & 1 compile total
        ok &= Check(renderAndRead(world50, GeometryVisibilityMode::VisibilityIndexed, vis50),
                    std::string(tag) + ": 50 MaterialInstances VisibilityIndexed render must succeed");
        const size_t psoAfterWarmup = RHI::RHIPipelineCache::Get().GetCacheSize();
        const uint64_t psoMissBefore = RHI::RHIPipelineCache::Get().GetMissCount();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        renderer.RenderWorldView(world50, cam, &col, &dep, settings, nullptr, {}, false);
        device.WaitIdle();
        const size_t psoSteady = RHI::RHIPipelineCache::Get().GetCacheSize();
        const uint64_t psoMissAfter = RHI::RHIPipelineCache::Get().GetMissCount();
        const uint64_t compilesAfterVis = renderer.GetCustomProgramCache().GetMaterialGraphCompileCount();
        const auto& visStats = renderer.GetLastReceiverSurfaceStats();

        ok &= Check(compilesAfterVis == 1ull,
                    std::string(tag) + ": VisibilityIndexed over 50 instances must keep compileCount == 1");
        ok &= Check(psoSteady == psoAfterWarmup && psoMissAfter == psoMissBefore,
                    std::string(tag) + ": Steady-state 50-instance frame must trigger 0 PSO compilations");
        ok &= Check(visStats.EligibleVisDrawCount >= kInstanceCount && visStats.FallbackForwardDrawCount == 0u,
                    std::string(tag) + ": All 50 MaterialInstances must route through VisBuffer (0 Forward fallbacks)");

        // Verify red vs blue texture override pixels & Forward vs VisBuffer PSNR >= 45 dB
        const auto [px0x, px0y] = projectPixel(positions[0] + glm::vec3(0.0f, 0.0f, 0.225f));
        const auto [px1x, px1y] = projectPixel(positions[1] + glm::vec3(0.0f, 0.0f, 0.225f));
        const auto fwd0 = SampleCenterBoxAvg(fwd50, kW, kH, px0x, px0y, 1u);
        const auto fwd1 = SampleCenterBoxAvg(fwd50, kW, kH, px1x, px1y, 1u);
        const auto vis0 = SampleCenterBoxAvg(vis50, kW, kH, px0x, px0y, 1u);
        const auto vis1 = SampleCenterBoxAvg(vis50, kW, kH, px1x, px1y, 1u);
        const double psnr50 = ComputeImagePSNR(fwd50, vis50);
        std::cout << "[INFO] " << tag << " 50-Inst: compiles=" << compilesAfterVis
                  << " Fwd0=(" << int(fwd0[0]) << "," << int(fwd0[1]) << "," << int(fwd0[2]) << ")"
                  << " Fwd1=(" << int(fwd1[0]) << "," << int(fwd1[1]) << "," << int(fwd1[2]) << ")"
                  << " Vis0=(" << int(vis0[0]) << "," << int(vis0[1]) << "," << int(vis0[2]) << ")"
                  << " Vis1=(" << int(vis1[0]) << "," << int(vis1[1]) << "," << int(vis1[2]) << ")"
                  << " PSNR=" << psnr50 << " dB\n";

        ok &= Check(fwd0[0] > fwd0[2] + 30u && fwd1[2] > fwd1[0] + 30u,
                    std::string(tag) + ": CPUForward must render distinct Red vs Blue overridden textures across instances");
        ok &= Check(vis0[0] > vis0[2] + 30u && vis1[2] > vis1[0] + 30u,
                    std::string(tag) + ": VisBuffer must render distinct Red vs Blue overridden textures across instances");
        ok &= Check(psnr50 >= 45.0,
                    std::string(tag) + ": 50 MaterialInstances VisBuffer vs CPUForward PSNR must be >= 45 dB");

        // StaticSwitch permutation caching test: adding UseAltColor=true compiles 1 extra permutation (<= 2 total) & changes pixels to green
        {
            MaterialInstanceDocument altInst = MaterialInstanceCodec::Create("MI_AltGreen", masterRelPath, masterDoc.Identity);
            altInst.StaticSwitchOverrides["UseAltColor"] = true;
            const auto altPath = tempRoot / "materials/MI_AltGreen.kitematinst";
            ok &= Check(MaterialInstanceCodec::Save(altPath, altInst), "Save MI_AltGreen.kitematinst");
            ResolvedMaterialInstance resAlt{};
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialInstanceResolver::ResolveFromPath(altPath, resAlt, &diag), "Resolve MI_AltGreen");

            RenderWorld altWorld{};
            populateLight(altWorld);
            RenderMeshInstance inst{};
            inst.EntityID = 2001u;
            inst.StableUUID = 2001ull;
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 5.5f));
            inst.PrevWorldTransform = inst.WorldTransform;
            RenderMeshRecord meshRec{};
            meshRec.NativeMesh = cube;
            meshRec.NativeView = cubeView;
            RenderMaterialRecord matRec{};
            matRec.UseMaterialGraph = true;
            matRec.MaterialPath = resAlt.RootMasterPath;
            matRec.MaterialInstancePath = resAlt.InstancePath;
            matRec.GraphPermutationKey = resAlt.PermutationKey;
            altWorld.EmplaceMeshInstance(inst, meshRec, matRec);

            std::vector<uint32_t> altPx;
            ok &= Check(renderAndRead(altWorld, GeometryVisibilityMode::VisibilityIndexed, altPx),
                        std::string(tag) + ": StaticSwitch=true permutation render must succeed");
            const uint64_t compilesAfterSwitch = renderer.GetCustomProgramCache().GetMaterialGraphCompileCount();
            const auto altCenter = SampleCenterBoxAvg(altPx, kW, kH, kW / 2u, kH / 2u, 2u);
            std::cout << "[INFO] " << tag << " StaticSwitch=true: compiles=" << compilesAfterSwitch
                      << " RGB=(" << int(altCenter[0]) << "," << int(altCenter[1]) << "," << int(altCenter[2]) << ")\n";
            ok &= Check(compilesAfterSwitch <= 2ull,
                        std::string(tag) + ": Master + 1 toggled StaticSwitch must require <= 2 compiles");
            ok &= Check(altCenter[1] > altCenter[0] + 30u && altCenter[1] > altCenter[2] + 30u,
                        std::string(tag) + ": StaticSwitch=true must sample DetailMap green texture");
        }

        // Missing texture override fallback + Broken cycle SceneExtraction magenta fallback
        {
            MaterialInstanceDocument missingTexInst = MaterialInstanceCodec::Create("MI_MissingTex", masterRelPath, masterDoc.Identity);
            missingTexInst.TextureOverrides["AlbedoMap"] = "textures/nonexistent_override.tga";
            const auto missingTexPath = tempRoot / "materials/MI_MissingTex.kitematinst";
            ok &= Check(MaterialInstanceCodec::Save(missingTexPath, missingTexInst), "Save MI_MissingTex");

            MaterialInstanceDocument brokenA = MaterialInstanceCodec::Create("MI_BrokenA", "materials/MI_BrokenB.kitematinst");
            MaterialInstanceDocument brokenB = MaterialInstanceCodec::Create("MI_BrokenB", "materials/MI_BrokenA.kitematinst");
            ok &= Check(MaterialInstanceCodec::Save(tempRoot / "materials/MI_BrokenA.kitematinst", brokenA), "Save MI_BrokenA");
            ok &= Check(MaterialInstanceCodec::Save(tempRoot / "materials/MI_BrokenB.kitematinst", brokenB), "Save MI_BrokenB");

            Scene scene;
            {
                auto e1 = scene.CreateEntity("ValidMissingTexEntity");
                auto& tc1 = e1.GetComponent<TransformComponent>();
                tc1.Translation = { -0.8f, 0.0f, 5.5f };
                auto& mr1 = e1.AddComponent<MeshInstance3D>();
                mr1.RHIMeshAsset = cube;
                auto& mc1 = e1.AddComponent<MaterialComponent>();
                mc1.AssetPath = "materials/MI_MissingTex.kitematinst";
                mc1.UseMaterialGraph = true;
            }
            {
                auto e2 = scene.CreateEntity("BrokenCycleEntity");
                auto& tc2 = e2.GetComponent<TransformComponent>();
                tc2.Translation = { 0.8f, 0.0f, 5.5f };
                auto& mr2 = e2.AddComponent<MeshInstance3D>();
                mr2.RHIMeshAsset = cube;
                auto& mc2 = e2.AddComponent<MaterialComponent>();
                mc2.AssetPath = "materials/MI_BrokenA.kitematinst";
                mc2.UseMaterialGraph = true;
            }

            RenderWorld extractedWorld = ExtractRenderWorld(scene);
            ok &= Check(extractedWorld.MaterialTable.size() >= 2u,
                        std::string(tag) + ": SceneExtraction must extract both MaterialInstance entities");
            bool foundMissingTexFallbackClean = false;
            bool foundBrokenMagenta = false;
            for (const auto& mat : extractedWorld.MaterialTable) {
                if (mat.MaterialInstancePath.find("MI_MissingTex") != std::string::npos) {
                    foundMissingTexFallbackClean = mat.UseMaterialGraph && !mat.MaterialInstanceError &&
                        mat.MaterialPath == masterRelPath;
                }
                if (mat.MaterialInstancePath.find("MI_BrokenA") != std::string::npos) {
                    foundBrokenMagenta = !mat.UseMaterialGraph && mat.MaterialInstanceError &&
                        !mat.MaterialInstanceDiagnostic.empty() &&
                        mat.AlbedoColor.r > 0.9f && mat.AlbedoColor.g < 0.1f && mat.AlbedoColor.b > 0.9f;
                }
            }
            ok &= Check(foundMissingTexFallbackClean,
                        std::string(tag) + ": SceneExtraction must resolve MI_MissingTex cleanly to master");
            ok &= Check(foundBrokenMagenta,
                        std::string(tag) + ": SceneExtraction must flag MI_BrokenA with magenta fallback + diagnostic");

            populateLight(extractedWorld);
            std::vector<uint32_t> fallbackPx;
            ok &= Check(renderAndRead(extractedWorld, GeometryVisibilityMode::VisibilityIndexed, fallbackPx),
                        std::string(tag) + ": Extracted missing-tex + broken-chain scene must render without crash");
            const auto [mx, my] = projectPixel({ 0.8f, 0.0f, 5.725f });
            const auto brokenSample = SampleCenterBoxAvg(fallbackPx, kW, kH, mx, my, 2u);
            std::cout << "[INFO] " << tag << " BrokenCycle Magenta RGB=("
                      << int(brokenSample[0]) << "," << int(brokenSample[1]) << "," << int(brokenSample[2]) << ")\n";
            ok &= Check(brokenSample[0] > 180u && brokenSample[2] > 180u &&
                        brokenSample[1] < 100u && brokenSample[0] > brokenSample[1] + 100u,
                        std::string(tag) + ": Broken MaterialInstance must render magenta fallback color");
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": RHIDevice reported GPU validation/device error during MaterialInstance tests");
        std::cout << "[INFO] M36 MaterialInstance GPU suite (" << tag << "): " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestMaterialInstanceCPUContracts(), "TestMaterialInstanceCPUContracts");
    ok &= Check(RunBackendMaterialInstanceTests(Kite::RHI::RHIType::Direct3D12), "RunBackendMaterialInstanceTests(D3D12)");
    ok &= Check(RunBackendMaterialInstanceTests(Kite::RHI::RHIType::Vulkan), "RunBackendMaterialInstanceTests(Vulkan)");
    if (!ok) {
        std::cerr << "[FAIL] KiteMaterialInstanceTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteMaterialInstanceTests checks passed.\n";
    return 0;
}
