#include <Kite/AssetDSL.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/DynamicMaterialInstance.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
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

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteMPC_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets/materials", ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteFixtureProject(const std::filesystem::path& projPath) {
        auto proj = std::make_shared<Project>();
        proj->GetConfig().Name = "MPCFixture";
        proj->GetConfig().AssetDirectory = "assets";
        ProjectSerializer serializer(proj);
        return serializer.Serialize(projPath);
    }

    MaterialGraphDocument BuildMPCGraph(const std::string& mpcVfs, bool withWpo) {
        MaterialGraphDocument doc = MaterialGraph::Create("M_MPC_Test");
        doc.Identity = withWpo ? 808001ull : 808002ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        MaterialGraphNode tintNode{};
        tintNode.ID = 2u;
        tintNode.Type = "CollectionParameter";
        tintNode.Properties = {
            { "collectionPath", mpcVfs },
            { "parameterName", std::string("GlobalTint") },
            { "parameterKind", std::string("Vector") },
            { "slotIndex", MakeVal(MaterialValueType::Float, { 0.0f }) },
            { "parameterIndex", MakeVal(MaterialValueType::Float, { 0.0f }) }
        };
        tintNode.Outputs = {
            { "value", MaterialValueType::Float, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "rgba", MaterialValueType::Float4, {} }
        };

        MaterialGraphNode brightNode{};
        brightNode.ID = 3u;
        brightNode.Type = "CollectionParameter";
        brightNode.Properties = {
            { "collectionPath", mpcVfs },
            { "parameterName", std::string("GlobalBrightness") },
            { "parameterKind", std::string("Scalar") },
            { "slotIndex", MakeVal(MaterialValueType::Float, { 0.0f }) },
            { "parameterIndex", MakeVal(MaterialValueType::Float, { 0.0f }) }
        };
        brightNode.Outputs = {
            { "value", MaterialValueType::Float, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "rgba", MaterialValueType::Float4, {} }
        };

        MaterialGraphNode mulNode{};
        mulNode.ID = 4u;
        mulNode.Type = "Multiply";
        mulNode.Inputs = {
            { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} }
        };
        mulNode.Outputs = { { "result", MaterialValueType::Float3, {} } };

        MaterialGraphNode roughConst{};
        roughConst.ID = 5u;
        roughConst.Type = "Constant";
        roughConst.Properties = { { "value", MakeVal(MaterialValueType::Float, { 0.7f }) } };
        roughConst.Outputs = { { "value", MaterialValueType::Float, {} } };

        doc.Nodes.push_back(std::move(tintNode));
        doc.Nodes.push_back(std::move(brightNode));
        doc.Nodes.push_back(std::move(mulNode));
        doc.Nodes.push_back(std::move(roughConst));
        doc.Connections = {
            { { 2u, "rgb" }, { 4u, "a" } },
            { { 3u, "value" }, { 4u, "b" } },
            { { 4u, "result" }, { 1u, "BaseColor" } },
            { { 5u, "value" }, { 1u, "Roughness" } }
        };

        if (withWpo) {
            doc.Nodes[0].Inputs.push_back({
                "WorldPositionOffset",
                MaterialValueType::Float3,
                MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                {}
            });

            MaterialGraphNode wpoConst{};
            wpoConst.ID = 6u;
            wpoConst.Type = "Constant";
            wpoConst.Properties = { { "value", MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }) } };
            wpoConst.Outputs = { { "value", MaterialValueType::Float3, {} } };

            MaterialGraphNode mulWpo{};
            mulWpo.ID = 7u;
            mulWpo.Type = "Multiply";
            mulWpo.Inputs = {
                { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }), {} },
                { "b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} }
            };
            mulWpo.Outputs = { { "result", MaterialValueType::Float3, {} } };
            doc.Nodes.push_back(std::move(wpoConst));
            doc.Nodes.push_back(std::move(mulWpo));
            doc.Connections.push_back({ { 6u, "value" }, { 7u, "a" } });
            doc.Connections.push_back({ { 3u, "value" }, { 7u, "b" } });
            doc.Connections.push_back({ { 7u, "result" }, { 1u, "WorldPositionOffset" } });
        }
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
        bd.DebugName = "MPCGPUReadback";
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

    std::array<uint8_t, 3> SampleRegion(const std::vector<uint32_t>& px, uint32_t w, uint32_t cx, uint32_t cy) {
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

    std::array<uint8_t, 3> SampleCenter(const std::vector<uint32_t>& px, uint32_t w, uint32_t h) {
        return SampleRegion(px, w, w / 2u, h / 2u);
    }

    bool WriteSolidTGA4x4(const std::filesystem::path& path, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::array<uint8_t, 18 + 4 * 4 * 4> tga{};
        tga[2] = 2;
        tga[12] = 4;
        tga[14] = 4;
        tga[16] = 32;
        tga[17] = 8;
        for (size_t i = 18; i < tga.size(); i += 4) {
            tga[i + 0] = b;
            tga[i + 1] = g;
            tga[i + 2] = r;
            tga[i + 3] = a;
        }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(tga.data()), static_cast<std::streamsize>(tga.size()));
        return f.good();
    }

    class MaterialTestScript : public ScriptableEntity {
    public:
        using ScriptableEntity::CreateDynamicMaterialInstance;
        using ScriptableEntity::SetMaterialScalar;
        using ScriptableEntity::SetMaterialVector;
        using ScriptableEntity::SetMaterialTexture;
        using ScriptableEntity::SetMaterialCollectionScalar;
        using ScriptableEntity::SetMaterialCollectionVector;
    };

    MaterialGraphDocument BuildMIDGraph(const std::string& mpcVfs, const std::string& defaultTexVfs) {
        MaterialGraphDocument doc = MaterialGraph::Create("M_MID_Soak");
        doc.Identity = 808003ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Parameters = {
            { "TintColor", MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "Gain", MakeVal(MaterialValueType::Float, { 1.0f }), {} }
        };

        MaterialGraphNode uvNode{ 2u, "InputUV", {}, {}, {}, {}, { { "uv", MaterialValueType::Float2, {} } }, {} };

        MaterialGraphNode texNode{};
        texNode.ID = 3u;
        texNode.Type = "TextureParameter2D";
        texNode.Properties = {
            { "parameterName", std::string("AlbedoTex") },
            { "texturePath", defaultTexVfs },
            { "colorSpace", std::string("sRGB") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("White") }
        };
        texNode.Inputs = { { "uv", MaterialValueType::Float2, MakeVal(MaterialValueType::Float2, { 0.0f, 0.0f }), {} } };
        texNode.Outputs = {
            { "rgba", MaterialValueType::Float4, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "a", MaterialValueType::Float, {} }
        };

        MaterialGraphNode tintParam{};
        tintParam.ID = 4u;
        tintParam.Type = "ParameterRef";
        tintParam.Attributes = { { "parameter", std::string("TintColor") } };
        tintParam.Outputs = { { "value", MaterialValueType::Float3, {} } };

        MaterialGraphNode gainParam{};
        gainParam.ID = 5u;
        gainParam.Type = "ParameterRef";
        gainParam.Attributes = { { "parameter", std::string("Gain") } };
        gainParam.Outputs = { { "value", MaterialValueType::Float, {} } };

        MaterialGraphNode mpcBright{};
        mpcBright.ID = 6u;
        mpcBright.Type = "CollectionParameter";
        mpcBright.Properties = {
            { "collectionPath", mpcVfs },
            { "parameterName", std::string("GlobalBrightness") },
            { "parameterKind", std::string("Scalar") },
            { "slotIndex", MakeVal(MaterialValueType::Float, { 0.0f }) },
            { "parameterIndex", MakeVal(MaterialValueType::Float, { 0.0f }) }
        };
        mpcBright.Outputs = {
            { "value", MaterialValueType::Float, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "rgba", MaterialValueType::Float4, {} }
        };

        MaterialGraphNode mulTexTint{};
        mulTexTint.ID = 7u;
        mulTexTint.Type = "Multiply";
        mulTexTint.Inputs = {
            { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "b", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} }
        };
        mulTexTint.Outputs = { { "result", MaterialValueType::Float3, {} } };

        MaterialGraphNode mulGain{};
        mulGain.ID = 8u;
        mulGain.Type = "Multiply";
        mulGain.Inputs = {
            { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} }
        };
        mulGain.Outputs = { { "result", MaterialValueType::Float3, {} } };

        MaterialGraphNode mulMpc{};
        mulMpc.ID = 9u;
        mulMpc.Type = "Multiply";
        mulMpc.Inputs = {
            { "a", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} }
        };
        mulMpc.Outputs = { { "result", MaterialValueType::Float3, {} } };

        MaterialGraphNode roughConst{};
        roughConst.ID = 10u;
        roughConst.Type = "Constant";
        roughConst.Properties = { { "value", MakeVal(MaterialValueType::Float, { 0.8f }) } };
        roughConst.Outputs = { { "value", MaterialValueType::Float, {} } };

        doc.Nodes.push_back(std::move(uvNode));
        doc.Nodes.push_back(std::move(texNode));
        doc.Nodes.push_back(std::move(tintParam));
        doc.Nodes.push_back(std::move(gainParam));
        doc.Nodes.push_back(std::move(mpcBright));
        doc.Nodes.push_back(std::move(mulTexTint));
        doc.Nodes.push_back(std::move(mulGain));
        doc.Nodes.push_back(std::move(mulMpc));
        doc.Nodes.push_back(std::move(roughConst));
        doc.Connections = {
            { { 2u, "uv" }, { 3u, "uv" } },
            { { 3u, "rgb" }, { 7u, "a" } },
            { { 4u, "value" }, { 7u, "b" } },
            { { 7u, "result" }, { 8u, "a" } },
            { { 5u, "value" }, { 8u, "b" } },
            { { 8u, "result" }, { 9u, "a" } },
            { { 6u, "value" }, { 9u, "b" } },
            { { 9u, "result" }, { 1u, "BaseColor" } },
            { { 10u, "value" }, { 1u, "Roughness" } }
        };
        return doc;
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const double dr = double(a[i] & 0xFFu) - double(b[i] & 0xFFu);
            const double dg = double((a[i] >> 8u) & 0xFFu) - double((b[i] >> 8u) & 0xFFu);
            const double db = double((a[i] >> 16u) & 0xFFu) - double((b[i] >> 16u) & 0xFFu);
            mse += dr * dr + dg * dg + db * db;
        }
        mse /= (3.0 * static_cast<double>(a.size()));
        if (mse <= 1e-9) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    bool TestCPUChecks() {
        bool ok = true;

        static_assert(sizeof(MaterialCollectionGPUSlot) == 640);
        static_assert(sizeof(RenderMaterialCollectionSlotGPU) == 640);
        static_assert(sizeof(RenderWindEnvironment) == 3664);
        static_assert(RHIBindlessRegistry::kMaterialCollectionHeaderBytes == 2560u);

        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        const bool compilerInitHere = !RHIShaderCompiler::Get().IsInitialized();
        if (compilerInitHere) {
            ok &= Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        }

        // 1. MaterialParameterCollection Codec & Registry round-trip + CookGraph dependencies
        {
            ScopedTempDir tmp("CPU");
            const std::filesystem::path projPath = tmp.Root / "MPCProj.kiteproj";
            ok &= Check(WriteFixtureProject(projPath), "Write MPC fixture project");

            MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("GlobalWeatherMPC", 2u);
            mpc.Scalars.push_back({ "GlobalBrightness", 0.5f });
            mpc.Scalars.push_back({ "Wetness", 0.25f });
            mpc.Vectors.push_back({ "GlobalTint", glm::vec4(0.9f, 0.2f, 0.1f, 1.0f) });
            const std::filesystem::path mpcPath = tmp.Root / "assets/materials/GlobalWeather.kiteasset";
            std::string ioErr;
            ok &= Check(MaterialParameterCollectionCodec::Save(mpcPath, mpc, &ioErr),
                        "Save MPC .kiteasset failed: " + ioErr);
            ok &= Check(AssetDSL::PeekAssetKindFromFile(PathToUtf8(mpcPath)) == AssetKind::MaterialParameterCollection,
                        "PeekAssetKind must identify MaterialParameterCollection");

            MaterialParameterCollectionDocument loadedMpc{};
            ok &= Check(MaterialParameterCollectionCodec::Load(mpcPath, loadedMpc, &ioErr),
                        "Load MPC .kiteasset failed: " + ioErr);
            ok &= Check(loadedMpc.SlotIndex == 2u && loadedMpc.Scalars.size() == 2u && loadedMpc.Vectors.size() == 1u,
                        "Loaded MPC field mismatch");

            auto& reg = MaterialParameterCollectionRegistry::Get();
            reg.Clear();
            ok &= Check(reg.RegisterDocument("materials/GlobalWeather.kiteasset", loadedMpc, &ioErr),
                        "RegisterDocument failed: " + ioErr);

            uint32_t slotIdx = 99u, paramIdx = 99u;
            ok &= Check(reg.ResolveParameter("materials/GlobalWeather.kiteasset", "Wetness", false, slotIdx, paramIdx) &&
                        slotIdx == 2u && paramIdx == 1u,
                        "ResolveParameter scalar Wetness failed");
            ok &= Check(reg.ResolveParameter("materials/GlobalWeather.kiteasset", "GlobalTint", true, slotIdx, paramIdx) &&
                        slotIdx == 2u && paramIdx == 0u,
                        "ResolveParameter vector GlobalTint failed");

            // Test CookGraphBuilder dependency tracking
            const MaterialGraphDocument mgDoc = BuildMPCGraph("materials/GlobalWeather.kiteasset", true);
            const std::filesystem::path mgPath = tmp.Root / "assets/materials/M_MPCTest.kiteasset";
            MaterialGraphDiagnostic saveDiag{};
            const bool savedMg = MaterialGraph::Save(mgPath, mgDoc, &saveDiag);
            ok &= Check(savedMg,
                        "Save M_MPCTest failed [" + saveDiag.Code + "]: " + saveDiag.Message);

            {
                std::ofstream sc(tmp.Root / "assets/Main.kitescene");
                sc << "Scene: Main\n"
                   << "Entities:\n"
                   << "  - Entity: 1001\n"
                   << "    TagComponent:\n"
                   << "      Tag: \"Cube\"\n"
                   << "    TransformComponent:\n"
                   << "      Translation: [0.0, 0.0, 0.0]\n"
                   << "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
                   << "      Scale: [1.0, 1.0, 1.0]\n"
                   << "    MeshInstance3D:\n"
                   << "      AssetPath: \"builtin://cube\"\n"
                   << "    MaterialComponent:\n"
                   << "      AssetPath: \"materials/M_MPCTest.kiteasset\"\n"
                   << "      UseMaterialGraph: true\n";
            }

            // Rewrite project with startup scene
            auto proj = std::make_shared<Project>();
            proj->GetConfig().SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            proj->GetConfig().Name = "MPCFixture";
            proj->GetConfig().AssetDirectory = "assets";
            proj->GetConfig().StartScene = "Main.kitescene";
            proj->GetConfig().DefaultCookProfile = "Shipping";
            proj->GetConfig().CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            ProjectSerializer ser(proj);
            ok &= Check(ser.Serialize(projPath), "Re-serialize project with StartScene");

            CookSnapshot snap{};
            CookGraph graph{};
            CookGraphBuildOptions cookOpts{};
            cookOpts.ValidateScriptSymbols = false;
            ok &= Check(CookGraphBuilder::BuildFromProject(projPath, snap, graph, cookOpts) && !graph.HasErrors(),
                        "CookGraphBuilder must succeed with zero errors on MaterialParameterCollection references");

            bool hasMpcEdge = false;
            for (const auto& e : graph.Edges) {
                if (e.TargetKind == CookTargetKind::MaterialParameterCollection) {
                    hasMpcEdge = true;
                }
            }
            ok &= Check(hasMpcEdge, "CookGraphBuilder must emit RequiredRuntime edge to CookTargetKind::MaterialParameterCollection");

            // 2. Dual DXIL/SPIR-V lowering + compilation verification + EngineWind CB size + <= 64 DWORDs
            for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                CompiledMaterialGraphProgram prog{};
                MaterialGraphDiagnostic cmpDiag{};
                const bool compiledMg = MaterialGraphProgram::Compile(mgDoc, fmt, prog, &cmpDiag);
                ok &= Check(compiledMg,
                            "MaterialGraph with CollectionParameter compile failed [" + cmpDiag.Code + "]: " + cmpDiag.Message);
                ok &= Check(prog.Fragment.IsValid() && prog.VisMaterialEvalCS.IsValid() && prog.Vertex.IsValid(),
                            "Compiled CollectionParameter program must produce Vertex, Fragment, and VisMaterialEvalCS bytecodes");
                ok &= Check(prog.HasVisWPO && prog.VisWPORasterVS.IsValid() && prog.VisWPOMeshMS.IsValid() && prog.VisStage1ExtractWPOCS.IsValid(),
                            "Compiled CollectionParameter WPO program must produce valid VisWPORasterVS, VisWPOMeshMS, and VisStage1ExtractWPOCS bytecodes");
                ok &= Check(prog.Graph.SurfaceFunction.find("KiteSampleMaterialCollectionScalar(2u, 0u)") != std::string::npos &&
                            prog.Graph.SurfaceFunction.find("KiteSampleMaterialCollectionVector(2u, 0u)") != std::string::npos,
                            "Forward+ HLSL must call KiteSampleMaterialCollectionScalar/Vector with resolved slot 2");
                ok &= Check(prog.VisMaterialEvalGraph.SurfaceFunction.find("KiteLoadMaterialCollectionScalarBindless(2u, 0u)") != std::string::npos &&
                            prog.VisMaterialEvalGraph.SurfaceFunction.find("KiteLoadMaterialCollectionVectorBindless(2u, 0u)") != std::string::npos,
                            "VisBuffer compute HLSL must call KiteLoadMaterialCollection*Bindless with resolved slot 2");
                ok &= Check(prog.Graph.WPOFunction.find("KiteSampleMaterialCollectionScalar(2u, 0u)") != std::string::npos,
                            "WPO HLSL must sample MaterialParameterCollection via EngineWind");
            }

            // 3. DynamicMaterialInstance (MID) & ScriptableEntity CPU + Play-Mode isolation checks
            {
                const auto prevAssetDir = FileSystem::GetAssetDirectory();
                FileSystem::SetAssetDirectory(tmp.Root / "assets");

                ok &= Check(WriteSolidTGA4x4(tmp.Root / "assets/textures/red.tga", 255, 20, 20) &&
                            WriteSolidTGA4x4(tmp.Root / "assets/textures/blue.tga", 20, 60, 255),
                            "Write red/blue 4x4 TGA fixtures");

                const MaterialGraphDocument midGraphDoc = BuildMIDGraph("materials/GlobalWeather.kiteasset", "textures/red.tga");
                MaterialGraphDiagnostic midDiag{};
                const bool savedMid = MaterialGraph::Save(tmp.Root / "assets/materials/M_MIDTest.kiteasset", midGraphDoc, &midDiag);
                ok &= Check(savedMid, "Save M_MIDTest failed [" + midDiag.Code + "]: " + midDiag.Message);

                Scene scene;
                Entity graphEnt = scene.CreateEntity("GraphMID");
                graphEnt.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                auto& gmc = graphEnt.AddComponent<MaterialComponent>();
                gmc.AssetPath = "materials/M_MIDTest.kiteasset";
                gmc.UseMaterialGraph = true;

                MaterialTestScript graphScript;
                graphScript.SetEntity(graphEnt);
                ok &= Check(graphScript.CreateDynamicMaterialInstance(0u), "CreateDynamicMaterialInstance(0) must succeed");
                ok &= Check(!graphScript.CreateDynamicMaterialInstance(1u), "CreateDynamicMaterialInstance(slot>0) must return false");
                ok &= Check(graphScript.SetMaterialScalar("Gain", 1.75f), "SetMaterialScalar must succeed on MaterialGraph MID");
                ok &= Check(graphScript.SetMaterialVector("TintColor", glm::vec4(0.2f, 0.8f, 0.9f, 1.0f)),
                            "SetMaterialVector must succeed on MaterialGraph MID");
                ok &= Check(graphScript.SetMaterialTexture("AlbedoTex", "textures/blue.tga"),
                            "SetMaterialTexture must succeed on MaterialGraph MID");
                ok &= Check(graphScript.SetMaterialCollectionScalar("materials/GlobalWeather.kiteasset", "GlobalBrightness", 0.9f),
                            "SetMaterialCollectionScalar must update MPC");
                ok &= Check(graphScript.SetMaterialCollectionVector("materials/GlobalWeather.kiteasset", "GlobalTint", glm::vec4(0.1f, 0.8f, 0.2f, 1.0f)),
                            "SetMaterialCollectionVector must update MPC");

                RenderWorld extracted{};
                SceneExtractionOptions exOpts{};
                exOpts.ResolveResources = false;
                exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
                ExtractRenderWorldInto(scene, extracted, exOpts);
                bool foundGraphOverride = false;
                for (const auto& mrec : extracted.MaterialTable) {
                    if (mrec.MaterialPath == "materials/M_MIDTest.kiteasset") {
                        bool hasGain = false, hasTint = false, hasBlueTex = false;
                        for (const auto& ov : mrec.GraphOverrides) {
                            if (ov.Name == "Gain" && std::abs(ov.Value[0] - 1.75f) < 1e-4f) hasGain = true;
                            if (ov.Name == "TintColor" && ov.Type == RenderGraphOverrideType::Float3 &&
                                std::abs(ov.Value[1] - 0.8f) < 1e-4f) hasTint = true;
                        }
                        for (const auto& tov : mrec.GraphTextureOverrides) {
                            if (tov.ParameterName == "AlbedoTex" && tov.TexturePath == "textures/blue.tga") hasBlueTex = true;
                        }
                        foundGraphOverride = hasGain && hasTint && hasBlueTex;
                    }
                }
                ok &= Check(foundGraphOverride, "SceneExtraction must coerce MID Float3 vector & propagate Scalar + Texture overrides");

                // Flat BaseMaterial3D isolation test (sibling sharing same Material must stay untouched)
                auto sharedMat = std::make_shared<Material>("SharedFlat", 777001ull);
                sharedMat->SetAlbedoColor(glm::vec4(0.9f, 0.2f, 0.2f, 1.0f));
                sharedMat->SetRoughness(0.8f);
                sharedMat->SetAlbedoPath("textures/red.tga");

                Entity flatA = scene.CreateEntity("FlatA");
                flatA.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                flatA.AddComponent<MaterialComponent>(sharedMat->GetHandle(), sharedMat);

                Entity flatB = scene.CreateEntity("FlatB");
                flatB.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                flatB.AddComponent<MaterialComponent>(sharedMat->GetHandle(), sharedMat);

                MaterialTestScript flatScript;
                flatScript.SetEntity(flatA);
                ok &= Check(flatScript.CreateDynamicMaterialInstance(0u) &&
                            flatScript.SetMaterialScalar("Roughness", 0.12f) &&
                            flatScript.SetMaterialVector("AlbedoColor", glm::vec4(0.1f, 0.25f, 0.95f, 1.0f)) &&
                            flatScript.SetMaterialTexture("AlbedoMap", "textures/blue.tga"),
                            "Flat BaseMaterial3D MID mutations must succeed");
                ok &= Check(std::abs(sharedMat->GetRoughness() - 0.8f) < 1e-4f &&
                            std::abs(flatB.GetComponent<MaterialComponent>().Roughness - 0.8f) < 1e-4f &&
                            std::abs(flatA.GetComponent<MaterialComponent>().Roughness - 0.12f) < 1e-4f,
                            "Flat MID mutation must not affect shared Material or sibling entity");

                RenderWorld flatWorld{};
                ExtractRenderWorldInto(scene, flatWorld, exOpts);
                bool sawFlatAOverride = false, sawFlatBOriginal = false;
                for (const auto& mrec : flatWorld.MaterialTable) {
                    if (std::abs(mrec.Roughness - 0.12f) < 1e-4f && mrec.AlbedoMapPath == "textures/blue.tga") sawFlatAOverride = true;
                    if (std::abs(mrec.Roughness - 0.8f) < 1e-4f && mrec.AlbedoMapPath == "textures/red.tga") sawFlatBOriginal = true;
                }
                ok &= Check(sawFlatAOverride && sawFlatBOriginal,
                            "SceneExtraction must preserve flat MID overrides while keeping sibling unmutated");

                // Play-Mode isolation test: Scene::Copy + OnRuntimeStop restores MPC defaults cleanly
                auto editorScene = std::make_shared<Scene>();
                Entity edEnt = editorScene->CreateEntity("EditorCube");
                edEnt.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                edEnt.AddComponent<MaterialComponent>(sharedMat->GetHandle(), sharedMat);
                auto runtimeScene = Scene::Copy(editorScene);
                ok &= Check(runtimeScene != nullptr, "Scene::Copy must succeed for Play-Mode isolation test");
                if (runtimeScene) {
                    runtimeScene->OnRuntimeStart(nullptr);
                    Entity rtEnt = runtimeScene->GetEntityByUUID(edEnt.GetUUID());
                    ok &= Check(static_cast<bool>(rtEnt), "Runtime scene must contain cloned EditorCube");
                    MaterialTestScript rtScript;
                    rtScript.SetEntity(rtEnt);
                    ok &= Check(rtScript.SetMaterialScalar("Roughness", 0.05f) &&
                                rtScript.SetMaterialCollectionScalar("materials/GlobalWeather.kiteasset", "GlobalBrightness", 1.95f),
                                "Play-mode script MID & MPC mutations must succeed");
                    ok &= Check(std::abs(edEnt.GetComponent<MaterialComponent>().Roughness - 0.8f) < 1e-4f,
                                "Runtime MID mutation must not leak back to EditorScene");
                    runtimeScene->OnRuntimeStop(nullptr);
                    const auto restoredBright = reg.GetScalar("materials/GlobalWeather.kiteasset", "GlobalBrightness");
                    ok &= Check(restoredBright.has_value() && std::abs(*restoredBright - 0.5f) < 1e-4f,
                                "Scene::OnRuntimeStop must reset MPC overrides back to authored default (0.5)");
                }

                FileSystem::SetAssetDirectory(prevAssetDir);
            }
            reg.Clear();
        }

        if (compilerInitHere && RHIShaderCompiler::Get().IsInitialized()) {
            RHIShaderCompiler::Get().Shutdown();
        }
        return ok;
    }

    bool RunBackendGPU(RHIType backend,
                       std::vector<uint32_t>& outRedVisPx,
                       std::vector<uint32_t>& outCyanVisPx,
                       std::vector<uint32_t>& outMidEndVisPx) {
        const char* tag = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        bool ok = true;

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[FAIL] RHIDevice::Init failed on " << tag << "\n";
            return false;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                MaterialParameterCollectionRegistry::Get().Clear();
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
            return false;
        }

        const uint64_t valStart = GetRHIValidationErrorCount();
        {
            ScopedTempDir tmp(std::string("GPU_") + tag);
            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");

            MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("WeatherGPU", 0u);
            mpc.Scalars.push_back({ "GlobalBrightness", 0.5f });
            mpc.Vectors.push_back({ "GlobalTint", glm::vec4(1.0f, 0.1f, 0.1f, 1.0f) });
            const std::filesystem::path mpcPath = tmp.Root / "assets/materials/WeatherGPU.kiteasset";
            std::string ioErr;
            ok &= Check(MaterialParameterCollectionCodec::Save(mpcPath, mpc, &ioErr),
                        std::string(tag) + ": Save MPC failed: " + ioErr);

            auto& reg = MaterialParameterCollectionRegistry::Get();
            reg.Clear();
            ok &= Check(reg.RegisterOrLoad("materials/WeatherGPU.kiteasset", nullptr, &ioErr),
                        std::string(tag) + ": RegisterOrLoad MPC failed: " + ioErr);

            const MaterialGraphDocument mgDoc = BuildMPCGraph("materials/WeatherGPU.kiteasset", false);
            const std::string mgVfs = "materials/M_MPCGpuTest.kiteasset";
            MaterialGraphDiagnostic saveDiag{};
            const bool savedGpuMg = MaterialGraph::Save(tmp.Root / "assets" / mgVfs, mgDoc, &saveDiag);
            ok &= Check(savedGpuMg,
                        std::string(tag) + ": Save M_MPCGpuTest failed [" + saveDiag.Code + "]: " + saveDiag.Message);

            RHISceneRenderer renderer;
            ok &= Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed");
            struct RendererGuard {
                RHIDevice* D = nullptr; RHISceneRenderer* R = nullptr;
                ~RendererGuard() { if (D) D->WaitIdle(); if (R) R->Shutdown(); }
            } renGuard{ &device, &renderer };
            renderer.SetAsyncMaterialGraphCompilation(false);

            ok &= Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init failed");
            auto cubeMesh = RHIMeshRegistry::Get().GetCube();
            ok &= Check(cubeMesh != nullptr, std::string(tag) + ": GetCube failed");

            constexpr uint32_t kW = 128u, kH = 128u;
            RHITexture colorTex, depthTex;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "MPCGPUColor");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            ok &= Check(colorTex.Init(colDesc) &&
                        depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "MPCGPUDepth")),
                        std::string(tag) + ": RT init failed");

            PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 100.0f);
            const glm::vec3 eye{ 0.0f, 0.0f, 3.0f };
            cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            Scene scene;
            Entity sunEnt = scene.CreateEntity("Sun");
            auto& dl = sunEnt.AddComponent<DirectionalLightComponent>();
            dl.DirectionMode = SunDirectionMode::AzimuthElevation;
            dl.Azimuth = 15.0f;
            dl.Elevation = 25.0f;
            dl.Color = glm::vec3(1.0f);
            dl.Intensity = 1.6f;
            dl.AmbientIntensity = 0.35f;
            dl.CastShadows = false;
            dl.AtmosphereSunLight = false;

            Entity cubeEnt = scene.CreateEntity("Cube");
            auto& meshInst = cubeEnt.AddComponent<MeshInstance3D>();
            meshInst.AssetPath = "builtin://cube";
            meshInst.RHIMeshAsset = cubeMesh;
            auto& matComp = cubeEnt.AddComponent<MaterialComponent>();
            matComp.AssetPath = mgVfs;
            matComp.UseMaterialGraph = true;

            auto renderPassMode = [&](GeometryVisibilityMode mode, std::vector<uint32_t>& outPx) -> bool {
                SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
                settings.GeometryRouteMode = mode;
                settings.EnableBindlessMaterials = true;
                settings.EnableClusteredLighting = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;

                SceneExtractionOptions exOpts{};
                exOpts.CameraOverride = &cam;
                exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
                exOpts.ResolveResources = true;

                for (int f = 0; f < 2; ++f) {
                    RenderWorld w{};
                    ExtractRenderWorldInto(scene, w, exOpts);
                    if (!ResolveRenderWorldResources(w)) return false;
                    renderer.RenderWorldView(w, cam, &colorTex, &depthTex, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                return ReadbackRGBA8(device, colorTex, outPx);
            };

            // Warm up both Forward+ and VisBuffer pipelines under State 0 (Red, brightness 0.5)
            std::vector<uint32_t> redFwdPx, cyanFwdPx;
            ok &= Check(renderPassMode(GeometryVisibilityMode::CPUForward, redFwdPx),
                        std::string(tag) + ": Forward+ red render failed");
            ok &= Check(renderPassMode(GeometryVisibilityMode::VisibilityIndexed, outRedVisPx),
                        std::string(tag) + ": VisBuffer red render failed");

            const uint64_t compilesAfterWarmup = RHIShaderCompiler::Get().GetDXCCompileCount();

            // Mutate MPC live -> bright cyan with 0 shader recompilations!
            ok &= Check(reg.SetVector("materials/WeatherGPU.kiteasset", "GlobalTint", glm::vec4(0.1f, 0.9f, 1.0f, 1.0f)) &&
                        reg.SetScalar("materials/WeatherGPU.kiteasset", "GlobalBrightness", 1.0f),
                        std::string(tag) + ": Live SetVector/SetScalar failed");

            ok &= Check(renderPassMode(GeometryVisibilityMode::CPUForward, cyanFwdPx),
                        std::string(tag) + ": Forward+ cyan render failed");
            ok &= Check(renderPassMode(GeometryVisibilityMode::VisibilityIndexed, outCyanVisPx),
                        std::string(tag) + ": VisBuffer cyan render failed");

            const uint64_t compilesAfterMutation = RHIShaderCompiler::Get().GetDXCCompileCount();
            ok &= Check(compilesAfterMutation == compilesAfterWarmup,
                        std::string(tag) + ": Mutating MPC must trigger 0 DXC shader recompiles (before=" +
                        std::to_string(compilesAfterWarmup) + ", after=" + std::to_string(compilesAfterMutation) + ")");

            const auto rf = SampleCenter(redFwdPx, kW, kH);
            const auto rv = SampleCenter(outRedVisPx, kW, kH);
            const auto cf = SampleCenter(cyanFwdPx, kW, kH);
            const auto cv = SampleCenter(outCyanVisPx, kW, kH);
            const double psnrRed = ComputePSNR(redFwdPx, outRedVisPx);
            const double psnrCyan = ComputePSNR(cyanFwdPx, outCyanVisPx);

            std::cout << "[INFO] " << tag << " MPC State0 Red Fwd=(" << int(rf[0]) << "," << int(rf[1]) << "," << int(rf[2])
                      << ") Vis=(" << int(rv[0]) << "," << int(rv[1]) << "," << int(rv[2]) << ") PSNR=" << psnrRed << " dB\n";
            std::cout << "[INFO] " << tag << " MPC State1 Cyan Fwd=(" << int(cf[0]) << "," << int(cf[1]) << "," << int(cf[2])
                      << ") Vis=(" << int(cv[0]) << "," << int(cv[1]) << "," << int(cv[2]) << ") PSNR=" << psnrCyan << " dB\n";

            ok &= Check(rf[0] > rf[1] && rf[0] > rf[2] && rv[0] > rv[1] && rv[0] > rv[2],
                        std::string(tag) + ": State 0 must render red on both Forward+ and VisBuffer");
            ok &= Check(cf[1] > cf[0] && cf[2] > cf[0] && cv[1] > cv[0] && cv[2] > cv[0],
                        std::string(tag) + ": State 1 must render cyan on both Forward+ and VisBuffer");
            ok &= Check((int(cf[1]) + int(cf[2])) > (int(rf[1]) + int(rf[2]) + 40) &&
                        (int(cv[1]) + int(cv[2])) > (int(rv[1]) + int(rv[2]) + 40),
                        std::string(tag) + ": State 1 brightness must exceed State 0");
            ok &= Check(psnrRed >= 40.0 && psnrCyan >= 40.0,
                        std::string(tag) + ": Forward+ <-> VisBuffer MPC PSNR must be >= 40 dB");

            // 100-frame live ScriptableEntity MID + TextureSwap + MPC soak test
            {
                ok &= Check(WriteSolidTGA4x4(tmp.Root / "assets/textures/red.tga", 255, 24, 24) &&
                            WriteSolidTGA4x4(tmp.Root / "assets/textures/blue.tga", 24, 64, 255),
                            std::string(tag) + ": Write soak red/blue TGA textures");
                ok &= Check(reg.SetVector("materials/WeatherGPU.kiteasset", "GlobalTint", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f)) &&
                            reg.SetScalar("materials/WeatherGPU.kiteasset", "GlobalBrightness", 1.0f),
                            std::string(tag) + ": Reset MPC for soak");

                const MaterialGraphDocument midDoc = BuildMIDGraph("materials/WeatherGPU.kiteasset", "textures/red.tga");
                const std::string midVfs = "materials/M_MIDSoakGPU.kiteasset";
                MaterialGraphDiagnostic midDiag{};
                const bool savedMid = MaterialGraph::Save(tmp.Root / "assets" / midVfs, midDoc, &midDiag);
                ok &= Check(savedMid, std::string(tag) + ": Save M_MIDSoakGPU failed [" + midDiag.Code + "]: " + midDiag.Message);

                Scene soakScene;
                Entity sSun = soakScene.CreateEntity("Sun");
                auto& sdl = sSun.AddComponent<DirectionalLightComponent>();
                sdl.DirectionMode = SunDirectionMode::AzimuthElevation;
                sdl.Azimuth = 15.0f;
                sdl.Elevation = 25.0f;
                sdl.Color = glm::vec3(1.0f);
                sdl.Intensity = 1.6f;
                sdl.AmbientIntensity = 0.4f;
                sdl.CastShadows = false;
                sdl.AtmosphereSunLight = false;

                auto addSoakCube = [&](const char* name, float xPos) {
                    Entity e = soakScene.CreateEntity(name);
                    auto& tc = e.GetComponent<TransformComponent>();
                    tc.Translation = glm::vec3(xPos, 0.0f, 0.0f);
                    tc.Scale = glm::vec3(0.5f);
                    auto& mi = e.AddComponent<MeshInstance3D>();
                    mi.AssetPath = "builtin://cube";
                    mi.RHIMeshAsset = cubeMesh;
                    auto& mc = e.AddComponent<MaterialComponent>();
                    mc.AssetPath = midVfs;
                    mc.UseMaterialGraph = true;
                    return e;
                };

                Entity siblingEnt = addSoakCube("SiblingCube", -0.66f);
                Entity heroEnt = addSoakCube("HeroCube", 0.66f);
                (void)siblingEnt;

                MaterialTestScript heroScript;
                heroScript.SetEntity(heroEnt);
                ok &= Check(heroScript.CreateDynamicMaterialInstance(0u),
                            std::string(tag) + ": CreateDynamicMaterialInstance failed");

                PerspectiveCamera soakCam(45.0f, 1.0f, 0.1f, 100.0f);
                const glm::vec3 soakEye{ 0.0f, 0.0f, 3.2f };
                soakCam.SetViewMatrix(glm::lookAt(soakEye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), soakEye);

                auto renderSoakFrame = [&](GeometryVisibilityMode mode, bool resetTemp, std::vector<uint32_t>* outPx) -> bool {
                    SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
                    settings.GeometryRouteMode = mode;
                    settings.EnableBindlessMaterials = true;
                    settings.EnableClusteredLighting = true;
                    settings.EnableShadows = false;
                    settings.EnableSkybox = false;

                    SceneExtractionOptions exOpts{};
                    exOpts.CameraOverride = &soakCam;
                    exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
                    exOpts.ResolveResources = true;

                    RenderWorld w{};
                    ExtractRenderWorldInto(soakScene, w, exOpts);
                    if (!ResolveRenderWorldResources(w)) return false;
                    renderer.RenderWorldView(w, soakCam, &colorTex, &depthTex, settings, nullptr, {}, resetTemp);
                    if (!outPx) return renderer.WasLastRenderSuccessful();
                    if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                    return ReadbackRGBA8(device, colorTex, *outPx);
                };

                // Warm up both pipelines on Frame 0 (Red texture)
                std::vector<uint32_t> startFwdPx, startVisPx, endFwdPx;
                ok &= Check(renderSoakFrame(GeometryVisibilityMode::CPUForward, true, nullptr) &&
                            renderSoakFrame(GeometryVisibilityMode::CPUForward, false, &startFwdPx),
                            std::string(tag) + ": MID soak warmup Forward+ failed");
                ok &= Check(renderSoakFrame(GeometryVisibilityMode::VisibilityIndexed, false, nullptr) &&
                            renderSoakFrame(GeometryVisibilityMode::VisibilityIndexed, false, &startVisPx),
                            std::string(tag) + ": MID soak warmup VisBuffer failed");

                const uint64_t soakCompileBaseline = RHIShaderCompiler::Get().GetDXCCompileCount();
                uint32_t peakParamBlocks = 0u;

                for (uint32_t f = 0u; f < 100u; ++f) {
                    const float gain = 0.75f + 0.005f * static_cast<float>(f);
                    ok &= Check(heroScript.SetMaterialScalar("Gain", gain), std::string(tag) + ": Soak SetMaterialScalar failed");
                    if (f < 50u) {
                        ok &= Check(heroScript.SetMaterialVector("TintColor", glm::vec4(1.0f, 0.25f, 0.25f, 1.0f)),
                                    std::string(tag) + ": Soak SetMaterialVector red phase failed");
                    } else {
                        if (f == 50u) {
                            ok &= Check(heroScript.SetMaterialTexture("AlbedoTex", "textures/blue.tga"),
                                        std::string(tag) + ": Soak SetMaterialTexture blue swap failed");
                        }
                        ok &= Check(heroScript.SetMaterialVector("TintColor", glm::vec4(0.35f, 0.9f, 1.0f, 1.0f)) &&
                                    heroScript.SetMaterialCollectionScalar("materials/WeatherGPU.kiteasset", "GlobalBrightness", 1.25f),
                                    std::string(tag) + ": Soak SetMaterialVector/MPC blue phase failed");
                    }
                    ok &= Check(renderSoakFrame(GeometryVisibilityMode::VisibilityIndexed, false, nullptr),
                                std::string(tag) + ": Soak VisBuffer frame failed");
                    peakParamBlocks = std::max(peakParamBlocks, RHIBindlessRegistry::Get().GetDiagnostics().ActiveParamBlocks);
                }

                // Force GPU idle once and read back final VisBuffer + Forward+ frames for parity check
                ok &= Check(renderSoakFrame(GeometryVisibilityMode::VisibilityIndexed, false, &outMidEndVisPx),
                            std::string(tag) + ": MID soak end VisBuffer readback failed");
                ok &= Check(renderSoakFrame(GeometryVisibilityMode::CPUForward, false, &endFwdPx),
                            std::string(tag) + ": MID soak end Forward+ readback failed");

                const uint64_t soakCompileEnd = RHIShaderCompiler::Get().GetDXCCompileCount();
                const auto bindDiag = RHIBindlessRegistry::Get().GetDiagnostics();
                const auto heroStart = SampleRegion(startVisPx, kW, 96u, 64u);
                const auto heroEndVis = SampleRegion(outMidEndVisPx, kW, 96u, 64u);
                const auto heroEndFwd = SampleRegion(endFwdPx, kW, 96u, 64u);
                const auto sibEndVis = SampleRegion(outMidEndVisPx, kW, 32u, 64u);
                const double psnrMidEnd = ComputePSNR(endFwdPx, outMidEndVisPx);

                std::cout << "[INFO] " << tag << " MID 100f PeakParamBlocks=" << peakParamBlocks
                          << " ActiveParamBlocks=" << bindDiag.ActiveParamBlocks
                          << " Reclaimed=" << bindDiag.ReclaimedRetirements
                          << " Exhaustions=" << bindDiag.CapacityExhaustions << "\n";
                std::cout << "[INFO] " << tag << " HeroStart=(" << int(heroStart[0]) << "," << int(heroStart[1]) << "," << int(heroStart[2])
                          << ") HeroEndVis=(" << int(heroEndVis[0]) << "," << int(heroEndVis[1]) << "," << int(heroEndVis[2])
                          << ") HeroEndFwd=(" << int(heroEndFwd[0]) << "," << int(heroEndFwd[1]) << "," << int(heroEndFwd[2])
                          << ") SibEndVis=(" << int(sibEndVis[0]) << "," << int(sibEndVis[1]) << "," << int(sibEndVis[2])
                          << ") PSNR=" << psnrMidEnd << " dB\n";

                ok &= Check(soakCompileEnd == soakCompileBaseline,
                            std::string(tag) + ": 100-frame MID+TexSwap+MPC soak must trigger 0 DXC recompiles");
                ok &= Check(peakParamBlocks <= 32u && bindDiag.CapacityExhaustions == 0u && bindDiag.ReclaimedRetirements > 0u,
                            std::string(tag) + ": Bindless param heap must stay bounded and reclaim retired MID slots");
                ok &= Check(heroStart[0] > heroStart[2] &&
                            heroEndVis[2] > heroEndVis[0] &&
                            heroEndFwd[2] > heroEndFwd[0],
                            std::string(tag) + ": HeroCube must transition from red to blue on both Forward+ and VisBuffer");
                ok &= Check(sibEndVis[0] > sibEndVis[2],
                            std::string(tag) + ": Sibling non-MID cube must remain red-dominant");
                ok &= Check(psnrMidEnd >= 40.0,
                            std::string(tag) + ": Forward+ <-> VisBuffer MID end PSNR must be >= 40 dB");
            }

            FileSystem::SetAssetDirectory(prevDir);
        }

        // Verify 0 leaked bindless param blocks after renderer shutdown
        device.WaitIdle();
        RHIBindlessRegistry::Get().ReclaimRetiredSlots();
        ok &= Check(RHIBindlessRegistry::Get().GetDiagnostics().ActiveParamBlocks == 0u,
                    std::string(tag) + ": Bindless registry must have 0 leaked ActiveParamBlocks after renderer shutdown");

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 [NRI Error], got " + std::to_string(valEnd - valStart));
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") runGpu = false;
        if (std::string_view(argv[i]) == "--gpu") runCpu = false;
    }

    bool ok = true;
    if (runCpu) {
        ok &= TestCPUChecks();
        if (ok) std::cout << "[PASS] Test_MaterialCollectionsAndDynamicInstances CPU checks passed.\n";
    }
    if (runGpu) {
        std::vector<uint32_t> d3dRed, d3dCyan, d3dMidEnd, vkRed, vkCyan, vkMidEnd;
        ok &= RunBackendGPU(RHIType::Direct3D12, d3dRed, d3dCyan, d3dMidEnd);
        ok &= RunBackendGPU(RHIType::Vulkan, vkRed, vkCyan, vkMidEnd);
        const double psnrRed = ComputePSNR(d3dRed, vkRed);
        const double psnrCyan = ComputePSNR(d3dCyan, vkCyan);
        const double psnrMid = ComputePSNR(d3dMidEnd, vkMidEnd);
        std::cout << "[PARITY] D3D12 <-> Vulkan MPC/MID PSNR: Red=" << psnrRed << " dB, Cyan=" << psnrCyan
                  << " dB, MIDEnd=" << psnrMid << " dB\n";
        ok &= Check(psnrRed >= 45.0 && psnrCyan >= 45.0 && psnrMid >= 45.0,
                    "D3D12 <-> Vulkan MPC/MID parity must be >= 45 dB");
        if (ok) std::cout << "[PASS] Test_MaterialCollectionsAndDynamicInstances GPU checks passed.\n";
    }
    return ok ? 0 : 1;
}
