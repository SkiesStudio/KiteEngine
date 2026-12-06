#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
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

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    Kite::MaterialGraphPin MakePin(std::string name, Kite::MaterialValueType type,
                                   std::initializer_list<float> defVals = {}) {
        Kite::MaterialGraphPin p;
        p.Name = std::move(name);
        p.Type = type;
        if (defVals.size() > 0) {
            Kite::MaterialValue v;
            v.Type = type;
            v.Components.assign(defVals.begin(), defVals.end());
            p.Default = std::move(v);
        }
        return p;
    }

    Kite::MaterialValue MakeVal(Kite::MaterialValueType type, std::initializer_list<float> vals) {
        Kite::MaterialValue v{};
        v.Type = type;
        v.Components.assign(vals.begin(), vals.end());
        return v;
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
        rbDesc.DebugName = "M36Wave2Readback";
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

    Kite::MaterialGraphDocument BuildCutoutGraphDoc(const std::string& name, bool withWPO) {
        using namespace Kite;
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.SurfaceType = "Cutout";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Nodes.clear();

        // id=1 Master
        {
            MaterialGraphNode m{};
            m.ID = 1u;
            m.Type = "PBRMasterOutput";
            auto normDef = MakePin("Normal", MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f });
            m.Inputs = {
                MakePin("BaseColor", MaterialValueType::Float3, { 0.1f, 0.85f, 0.2f }),
                MakePin("Metallic", MaterialValueType::Float, { 0.0f }),
                MakePin("Roughness", MaterialValueType::Float, { 0.45f }),
                std::move(normDef),
                MakePin("Emission", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                MakePin("AO", MaterialValueType::Float, { 1.0f }),
                MakePin("Opacity", MaterialValueType::Float, { 1.0f })
            };
            if (withWPO) {
                m.Inputs.push_back(MakePin("WorldPositionOffset", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }));
            }
            doc.Nodes.push_back(std::move(m));
        }
        // id=2 InputUV -> id=3 Swizzle(x) -> id=4 Step(edge=0.5, x=u) -> Opacity
        {
            MaterialGraphNode uv{};
            uv.ID = 2u;
            uv.Type = "InputUV";
            uv.Outputs = { MakePin("uv", MaterialValueType::Float2) };
            doc.Nodes.push_back(std::move(uv));
        }
        {
            MaterialGraphNode swz{};
            swz.ID = 3u;
            swz.Type = "Swizzle";
            swz.Properties.push_back({ "mask", std::string("x") });
            swz.Inputs = { MakePin("in", MaterialValueType::Float2, { 0.0f, 0.0f }) };
            swz.Outputs = { MakePin("out", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(swz));
        }
        {
            MaterialGraphNode st{};
            st.ID = 4u;
            st.Type = "Step";
            st.Inputs = {
                MakePin("edge", MaterialValueType::Float, { 0.5f }),
                MakePin("x", MaterialValueType::Float, { 1.0f })
            };
            st.Outputs = { MakePin("result", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(st));
        }
        doc.Connections.push_back({ { 2u, "uv" }, { 3u, "in" } });
        doc.Connections.push_back({ { 3u, "out" }, { 4u, "x" } });
        doc.Connections.push_back({ { 4u, "result" }, { 1u, "Opacity" } });

        if (withWPO) {
            // Static lateral +0.12 Y lift via Constant
            MaterialGraphNode wpoC{};
            wpoC.ID = 5u;
            wpoC.Type = "Constant";
            wpoC.Properties.push_back({ "value", MakeVal(MaterialValueType::Float3, { 0.0f, 0.12f, 0.0f }) });
            wpoC.Outputs = { MakePin("value", MaterialValueType::Float3) };
            doc.Nodes.push_back(std::move(wpoC));
            doc.Connections.push_back({ { 5u, "value" }, { 1u, "WorldPositionOffset" } });
        }
        return doc;
    }

    Kite::MaterialGraphDocument BuildTimeWPOCasterDoc() {
        using namespace Kite;
        MaterialGraphDocument doc = MaterialGraph::Create("M_TimeWPOCaster");
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Nodes.clear();

        {
            MaterialGraphNode m{};
            m.ID = 1u;
            m.Type = "PBRMasterOutput";
            m.Inputs = {
                MakePin("BaseColor", MaterialValueType::Float3, { 0.8f, 0.3f, 0.2f }),
                MakePin("Metallic", MaterialValueType::Float, { 0.0f }),
                MakePin("Roughness", MaterialValueType::Float, { 0.5f }),
                MakePin("Normal", MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f }),
                MakePin("Emission", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                MakePin("AO", MaterialValueType::Float, { 1.0f }),
                MakePin("WorldPositionOffset", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f })
            };
            doc.Nodes.push_back(std::move(m));
        }
        // id=2 InputTime -> id=3 Sin -> id=4 Multiply(2.5) -> id=5 Multiply(float3(1,0,0)) -> WPO
        {
            MaterialGraphNode t{};
            t.ID = 2u;
            t.Type = "InputTime";
            t.Outputs = { MakePin("time", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(t));
        }
        {
            MaterialGraphNode s{};
            s.ID = 3u;
            s.Type = "Sin";
            s.Inputs = { MakePin("x", MaterialValueType::Float, { 0.0f }) };
            s.Outputs = { MakePin("result", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(s));
        }
        {
            MaterialGraphNode mul{};
            mul.ID = 4u;
            mul.Type = "Multiply";
            mul.Inputs = {
                MakePin("a", MaterialValueType::Float, { 0.0f }),
                MakePin("b", MaterialValueType::Float, { 2.5f })
            };
            mul.Outputs = { MakePin("result", MaterialValueType::Float) };
            doc.Nodes.push_back(std::move(mul));
        }
        {
            MaterialGraphNode vecMul{};
            vecMul.ID = 5u;
            vecMul.Type = "Multiply";
            vecMul.Inputs = {
                MakePin("a", MaterialValueType::Float3, { 1.0f, 0.0f, 0.0f }),
                MakePin("b", MaterialValueType::Float, { 0.0f })
            };
            vecMul.Outputs = { MakePin("result", MaterialValueType::Float3) };
            doc.Nodes.push_back(std::move(vecMul));
        }

        doc.Connections.push_back({ { 2u, "time" }, { 3u, "x" } });
        doc.Connections.push_back({ { 3u, "result" }, { 4u, "a" } });
        doc.Connections.push_back({ { 4u, "result" }, { 5u, "b" } });
        doc.Connections.push_back({ { 5u, "result" }, { 1u, "WorldPositionOffset" } });
        return doc;
    }

    bool TestMaterialFunctionAndMastersCPU() {
        using namespace Kite;
        bool ok = true;

        std::error_code ec;
        const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec) / "kite_m36_wave2_cpu";
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot / "functions", ec);
        struct EnvGuard {
            std::filesystem::path Dir;
            std::filesystem::path Prev;
            explicit EnvGuard(std::filesystem::path d) : Dir(std::move(d)), Prev(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(Dir);
            }
            ~EnvGuard() {
                FileSystem::SetAssetDirectory(Prev);
                std::error_code e;
                std::filesystem::remove_all(Dir, e);
            }
        } envGuard(tempRoot);

        // 1. All 4 builtin functions exist and parse
        const auto builtinFuncs = MaterialFunctionRegistry::ListBuiltinPaths();
        ok &= Check(builtinFuncs.size() == 4u, "Expected 4 built-in MaterialFunctions");
        for (const auto& fpath : builtinFuncs) {
            MaterialFunctionDocument fdoc{};
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialFunctionRegistry::DefaultLookup(fpath, fdoc, &diag),
                        "DefaultLookup must load built-in function '" + fpath + "': " + diag.Message);
            ok &= Check(!fdoc.Inputs.empty() && !fdoc.Outputs.empty(),
                        "Built-in function '" + fpath + "' must declare inputs and outputs");
        }

        // 2. Round-trip MaterialFunctionCodec + nesting + cycle + depth > 8 + missing
        MaterialFunctionDocument fnInner = MaterialFunctionCodec::Create("MF_InnerScale", "Math");
        fnInner.Identity = 77001ull;
        fnInner.Inputs = { { "Color", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }) } };
        fnInner.Outputs = { { "OutColor", MaterialValueType::Float3 } };
        fnInner.Nodes.clear();
        {
            MaterialGraphNode inN{};
            inN.ID = 1u;
            inN.Type = "FunctionInput";
            inN.Properties.push_back({ "name", std::string("Color") });
            inN.Properties.push_back({ "defaultValue", MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }) });
            inN.Outputs = { MakePin("value", MaterialValueType::Float3) };
            MaterialGraphNode mulN{};
            mulN.ID = 2u;
            mulN.Type = "Multiply";
            mulN.Inputs = {
                MakePin("a", MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }),
                MakePin("b", MaterialValueType::Float, { 0.5f })
            };
            mulN.Outputs = { MakePin("result", MaterialValueType::Float3) };
            MaterialGraphNode outN{};
            outN.ID = 3u;
            outN.Type = "FunctionOutput";
            outN.Properties.push_back({ "name", std::string("OutColor") });
            outN.Inputs = { MakePin("value", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }) };
            fnInner.Nodes = { inN, mulN, outN };
            fnInner.Connections = {
                { { 1u, "value" }, { 2u, "a" } },
                { { 2u, "result" }, { 3u, "value" } }
            };
        }
        const auto fnInnerPath = tempRoot / "functions/MF_InnerScale.kitematfunc";
        ok &= Check(MaterialFunctionCodec::Save(fnInnerPath, fnInner), "Save MF_InnerScale.kitematfunc");
        MaterialFunctionDocument fnInnerLoaded{};
        MaterialGraphDiagnostic fnLoadDiag{};
        ok &= Check(MaterialFunctionCodec::Load(fnInnerPath, fnInnerLoaded, &fnLoadDiag),
                    "Load MF_InnerScale.kitematfunc: " + fnLoadDiag.Message);
        ok &= Check(fnInnerLoaded.Identity == fnInner.Identity && fnInnerLoaded.Nodes.size() == 3u,
                    "MaterialFunctionCodec round-trip mismatch");

        MaterialFunctionDocument fnOuter = MaterialFunctionCodec::Create("MF_OuterWrap", "Math");
        fnOuter.Identity = 77002ull;
        fnOuter.Inputs = { { "Base", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }) } };
        fnOuter.Outputs = { { "Result", MaterialValueType::Float3 } };
        fnOuter.Nodes.clear();
        {
            MaterialGraphNode inN{};
            inN.ID = 1u;
            inN.Type = "FunctionInput";
            inN.Properties.push_back({ "name", std::string("Base") });
            inN.Outputs = { MakePin("value", MaterialValueType::Float3) };
            MaterialGraphNode callN{};
            callN.ID = 2u;
            callN.Type = "MaterialFunctionCall";
            callN.Properties.push_back({ "functionPath", std::string("functions/MF_InnerScale.kitematfunc") });
            callN.Inputs = { MakePin("Color", MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }) };
            callN.Outputs = { MakePin("OutColor", MaterialValueType::Float3) };
            MaterialGraphNode outN{};
            outN.ID = 3u;
            outN.Type = "FunctionOutput";
            outN.Properties.push_back({ "name", std::string("Result") });
            outN.Inputs = { MakePin("value", MaterialValueType::Float3) };
            fnOuter.Nodes = { inN, callN, outN };
            fnOuter.Connections = {
                { { 1u, "value" }, { 2u, "Color" } },
                { { 2u, "OutColor" }, { 3u, "value" } }
            };
        }
        ok &= Check(MaterialFunctionCodec::Save(tempRoot / "functions/MF_OuterWrap.kitematfunc", fnOuter), "Save MF_OuterWrap");

        // Compile graph using nested MaterialFunctionCall + builtin MF_WetnessPuddle + MaterialLayerBlend
        {
            MaterialGraphDocument g = MaterialGraph::Create("M_LayeredTest");
            g.Nodes.clear();
            {
                MaterialGraphNode m{};
                m.ID = 1u;
                m.Type = "PBRMasterOutput";
                m.Inputs = {
                    MakePin("BaseColor", MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }),
                    MakePin("Metallic", MaterialValueType::Float, { 0.0f }),
                    MakePin("Roughness", MaterialValueType::Float, { 0.5f }),
                    MakePin("Normal", MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f }),
                    MakePin("Emission", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                    MakePin("AO", MaterialValueType::Float, { 1.0f })
                };
                g.Nodes.push_back(std::move(m));
            }
            {
                MaterialGraphNode callOuter{};
                callOuter.ID = 2u;
                callOuter.Type = "MaterialFunctionCall";
                callOuter.Properties.push_back({ "functionPath", std::string("functions/MF_OuterWrap.kitematfunc") });
                callOuter.Inputs = { MakePin("Base", MaterialValueType::Float3, { 0.8f, 0.4f, 0.2f }) };
                callOuter.Outputs = { MakePin("Result", MaterialValueType::Float3) };
                g.Nodes.push_back(std::move(callOuter));
            }
            {
                MaterialGraphNode callWet{};
                callWet.ID = 3u;
                callWet.Type = "MaterialFunctionCall";
                callWet.Properties.push_back({ "functionPath", std::string("builtin://functions/MF_WetnessPuddle") });
                callWet.Inputs = {
                    MakePin("baseColor", MaterialValueType::Float3, { 0.2f, 0.2f, 0.2f }),
                    MakePin("roughness", MaterialValueType::Float, { 0.6f }),
                    MakePin("wetnessMask", MaterialValueType::Float, { 0.5f })
                };
                callWet.Outputs = {
                    MakePin("baseColor", MaterialValueType::Float3),
                    MakePin("roughness", MaterialValueType::Float)
                };
                g.Nodes.push_back(std::move(callWet));
            }
            {
                MaterialGraphNode blend{};
                blend.ID = 4u;
                blend.Type = "MaterialLayerBlend";
                blend.Inputs = {
                    MakePin("baseColorA", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                    MakePin("normalA", MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f }),
                    MakePin("roughnessA", MaterialValueType::Float, { 0.6f }),
                    MakePin("metallicA", MaterialValueType::Float, { 0.0f }),
                    MakePin("baseColorB", MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }),
                    MakePin("normalB", MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f }),
                    MakePin("roughnessB", MaterialValueType::Float, { 0.2f }),
                    MakePin("metallicB", MaterialValueType::Float, { 0.1f }),
                    MakePin("alpha", MaterialValueType::Float, { 0.4f })
                };
                blend.Outputs = {
                    MakePin("baseColor", MaterialValueType::Float3),
                    MakePin("normal", MaterialValueType::Float3),
                    MakePin("roughness", MaterialValueType::Float),
                    MakePin("metallic", MaterialValueType::Float)
                };
                g.Nodes.push_back(std::move(blend));
            }
            g.Connections = {
                { { 2u, "Result" }, { 3u, "baseColor" } },
                { { 2u, "Result" }, { 4u, "baseColorA" } },
                { { 3u, "baseColor" }, { 4u, "baseColorB" } },
                { { 3u, "roughness" }, { 4u, "roughnessB" } },
                { { 4u, "baseColor" }, { 1u, "BaseColor" } },
                { { 4u, "normal" }, { 1u, "Normal" } },
                { { 4u, "roughness" }, { 1u, "Roughness" } },
                { { 4u, "metallic" }, { 1u, "Metallic" } }
            };

            MaterialGraphIR ir{};
            MaterialGraphDiagnostic irDiag{};
            ok &= Check(MaterialGraph::Validate(g, ir, &irDiag),
                        "Nested MaterialFunction + MaterialLayerBlend Validate failed: " + irDiag.Code + " " + irDiag.Message);
            ok &= Check(ir.ReferencedFunctions.size() == 3u,
                        "Expected 3 referenced functions (MF_OuterWrap, MF_InnerScale, MF_WetnessPuddle), got " +
                        std::to_string(ir.ReferencedFunctions.size()));

            MaterialHLSLSource hlsl{};
            ok &= Check(MaterialGraphHLSL::Lower(g, hlsl, &irDiag),
                        "Nested MaterialFunction + MaterialLayerBlend Lower failed: " + irDiag.Message);
            ok &= Check(hlsl.SurfaceFunction.find("MaterialFunctionCall") == std::string::npos,
                        "Inlined HLSL must contain zero MaterialFunctionCall calls (0 runtime overhead)");
        }

        // Cycle rejection -> MG_FUNCTION_CYCLE
        {
            MaterialFunctionDocument cycA = MaterialFunctionCodec::Create("MF_CycA");
            MaterialFunctionDocument cycB = MaterialFunctionCodec::Create("MF_CycB");
            cycA.Outputs = { { "Out", MaterialValueType::Float } };
            cycB.Outputs = { { "Out", MaterialValueType::Float } };
            MaterialGraphNode callB{};
            callB.ID = 1u; callB.Type = "MaterialFunctionCall";
            callB.Properties.push_back({ "functionPath", std::string("functions/MF_CycB.kitematfunc") });
            callB.Outputs = { MakePin("Out", MaterialValueType::Float) };
            MaterialGraphNode outA{};
            outA.ID = 2u; outA.Type = "FunctionOutput";
            outA.Properties.push_back({ "name", std::string("Out") });
            outA.Inputs = { MakePin("value", MaterialValueType::Float) };
            cycA.Nodes = { callB, outA };
            cycA.Connections = { { { 1u, "Out" }, { 2u, "value" } } };

            MaterialGraphNode callA{};
            callA.ID = 1u; callA.Type = "MaterialFunctionCall";
            callA.Properties.push_back({ "functionPath", std::string("functions/MF_CycA.kitematfunc") });
            callA.Outputs = { MakePin("Out", MaterialValueType::Float) };
            cycB.Nodes = { callA, outA };
            cycB.Connections = { { { 1u, "Out" }, { 2u, "value" } } };

            ok &= Check(MaterialFunctionCodec::Save(tempRoot / "functions/MF_CycA.kitematfunc", cycA), "Save cycA");
            ok &= Check(MaterialFunctionCodec::Save(tempRoot / "functions/MF_CycB.kitematfunc", cycB), "Save cycB");

            MaterialGraphDocument cg = MaterialGraph::Create("M_CycHost");
            MaterialGraphNode hostCall{};
            hostCall.ID = 10u; hostCall.Type = "MaterialFunctionCall";
            hostCall.Properties.push_back({ "functionPath", std::string("functions/MF_CycA.kitematfunc") });
            hostCall.Outputs = { MakePin("Out", MaterialValueType::Float) };
            cg.Nodes.push_back(hostCall);
            cg.Connections = { { { 10u, "Out" }, { cg.Nodes[0].ID, "Roughness" } } };

            MaterialGraphIR cycIr{};
            MaterialGraphDiagnostic cycDiag{};
            ok &= Check(!MaterialGraph::Validate(cg, cycIr, &cycDiag) && cycDiag.Code == "MG_FUNCTION_CYCLE",
                        "Cyclic MaterialFunction call must fail with MG_FUNCTION_CYCLE (got " + cycDiag.Code + ")");
        }

        // Depth > MaxCallDepth (8) -> MG_FUNCTION_DEPTH_EXCEEDED
        {
            for (int d = 0; d <= 9; ++d) {
                MaterialFunctionDocument fnD = MaterialFunctionCodec::Create("MF_Chain_" + std::to_string(d));
                fnD.Outputs = { { "Out", MaterialValueType::Float } };
                if (d < 9) {
                    MaterialGraphNode callNext{};
                    callNext.ID = 1u; callNext.Type = "MaterialFunctionCall";
                    callNext.Properties.push_back({ "functionPath", "functions/MF_Chain_" + std::to_string(d + 1) + ".kitematfunc" });
                    callNext.Outputs = { MakePin("Out", MaterialValueType::Float) };
                    MaterialGraphNode outD{};
                    outD.ID = 2u; outD.Type = "FunctionOutput";
                    outD.Properties.push_back({ "name", std::string("Out") });
                    outD.Inputs = { MakePin("value", MaterialValueType::Float) };
                    fnD.Nodes = { callNext, outD };
                    fnD.Connections = { { { 1u, "Out" }, { 2u, "value" } } };
                } else {
                    MaterialGraphNode outD{};
                    outD.ID = 2u; outD.Type = "FunctionOutput";
                    outD.Properties.push_back({ "name", std::string("Out") });
                    outD.Inputs = { MakePin("value", MaterialValueType::Float, { 0.3f }) };
                    fnD.Nodes = { outD };
                }
                ok &= Check(MaterialFunctionCodec::Save(tempRoot / ("functions/MF_Chain_" + std::to_string(d) + ".kitematfunc"), fnD),
                            "Save chain function");
            }
            MaterialGraphDocument dg = MaterialGraph::Create("M_DepthHost");
            MaterialGraphNode call0{};
            call0.ID = 10u; call0.Type = "MaterialFunctionCall";
            call0.Properties.push_back({ "functionPath", std::string("functions/MF_Chain_0.kitematfunc") });
            call0.Outputs = { MakePin("Out", MaterialValueType::Float) };
            dg.Nodes.push_back(call0);
            dg.Connections = { { { 10u, "Out" }, { dg.Nodes[0].ID, "Roughness" } } };

            MaterialGraphIR depIr{};
            MaterialGraphDiagnostic depDiag{};
            ok &= Check(!MaterialGraph::Validate(dg, depIr, &depDiag) && depDiag.Code == "MG_FUNCTION_DEPTH_EXCEEDED",
                        "Depth > 8 MaterialFunction chain must fail with MG_FUNCTION_DEPTH_EXCEEDED (got " + depDiag.Code + ")");
        }

        // Missing function -> MG_FUNCTION_MISSING
        {
            MaterialGraphDocument mg = MaterialGraph::Create("M_MissingHost");
            MaterialGraphNode callMiss{};
            callMiss.ID = 10u; callMiss.Type = "MaterialFunctionCall";
            callMiss.Properties.push_back({ "functionPath", std::string("functions/DoesNotExist.kitematfunc") });
            callMiss.Outputs = { MakePin("Out", MaterialValueType::Float) };
            mg.Nodes.push_back(callMiss);
            mg.Connections = { { { 10u, "Out" }, { mg.Nodes[0].ID, "Roughness" } } };

            MaterialGraphIR missIr{};
            MaterialGraphDiagnostic missDiag{};
            ok &= Check(!MaterialGraph::Validate(mg, missIr, &missDiag) && missDiag.Code == "MG_FUNCTION_MISSING",
                        "Missing MaterialFunction call must fail with MG_FUNCTION_MISSING (got " + missDiag.Code + ")");
        }

        // 3. Built-in Master Materials + lossless legacy Material migration parity
        const auto builtinMasters = BuiltinMasterMaterials::ListBuiltinPaths();
        ok &= Check(builtinMasters.size() == 4u, "Expected 4 built-in Master Materials");
        for (const auto& mpath : builtinMasters) {
            const auto* mdoc = BuiltinMasterMaterials::FindBuiltin(mpath);
            ok &= Check(mdoc != nullptr, "FindBuiltin failed for '" + mpath + "'");
            if (mdoc) {
                MaterialHLSLSource hlsl{};
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphHLSL::Lower(*mdoc, hlsl, &diag),
                            "Built-in Master '" + mpath + "' failed HLSL lowering: " + diag.Message);
            }
        }

        {
            LegacyMaterialConversionInput stdIn{};
            stdIn.AlbedoColor = { 0.8f, 0.25f, 0.15f, 0.9f };
            stdIn.Roughness = 0.35f;
            stdIn.Metallic = 0.75f;
            stdIn.EmissionColor = { 0.1f, 0.4f, 0.9f };
            stdIn.EmissionIntensity = 2.0f;
            stdIn.AlbedoMapPath = "textures/albedo.tga";
            stdIn.UseAlbedoMap = true;
            stdIn.SurfaceType = "Cutout";

            LegacyMaterialConversionInput ccIn{};
            ccIn.AlbedoColor = { 0.9f, 0.1f, 0.1f, 1.0f };
            ccIn.Roughness = 0.2f;
            ccIn.ClearcoatStrength = 0.85f;
            ccIn.ClearcoatRoughness = 0.08f;

            LegacyMaterialConversionInput sssIn{};
            sssIn.AlbedoColor = { 0.95f, 0.7f, 0.6f, 1.0f };
            sssIn.SubsurfaceEnabled = true;
            sssIn.SubsurfaceColor = { 1.0f, 0.35f, 0.25f };
            sssIn.SubsurfaceRadius = 1.6f;

            LegacyMaterialConversionInput glassIn{};
            glassIn.AlbedoColor = { 0.9f, 0.98f, 1.0f, 1.0f };
            glassIn.RefractionEnabled = true;
            glassIn.RefractionStrength = 0.7f;
            glassIn.RefractionIOR = 1.52f;
            glassIn.Opacity = 0.25f;
            glassIn.SurfaceType = "Transparent";

            for (const auto& [label, inp] : std::vector<std::pair<std::string, LegacyMaterialConversionInput>>{
                     { "Standard", stdIn }, { "Clearcoat", ccIn }, { "Subsurface", sssIn }, { "Glass", glassIn } }) {
                MaterialInstanceDocument inst{};
                std::string parityErr;
                ok &= Check(BuiltinMasterMaterials::MigrateLegacyMaterialToInstance("MI_" + label, inp, inst),
                            "MigrateLegacyMaterialToInstance failed for " + label);
                ok &= Check(BuiltinMasterMaterials::VerifyLegacyMaterialMigrationParity(inp, inst, &parityErr),
                            "VerifyLegacyMaterialMigrationParity failed for " + label + ": " + parityErr);
            }
        }

        std::cout << "[INFO] M36 Wave 2 CPU checks: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

    bool RunBackendWave2Tests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "D3D12";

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

        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } guard;

        std::error_code ec;
        const std::filesystem::path tempRoot =
            std::filesystem::temp_directory_path(ec) / ("kite_m36_wave2_gpu_" + std::string(tag));
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot / "materials", ec);
        struct EnvGuard {
            std::filesystem::path Dir;
            std::filesystem::path Prev;
            explicit EnvGuard(std::filesystem::path d) : Dir(std::move(d)), Prev(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(Dir);
            }
            ~EnvGuard() {
                FileSystem::SetAssetDirectory(Prev);
                std::error_code e;
                std::filesystem::remove_all(Dir, e);
            }
        } envGuard(tempRoot);

        bool ok = true;

        // 1. Validate VSMShadowRasterHW reference contract < 64 DWORDs
        {
            const auto vsmLayout = BuildReferenceM23PipelineLayout(M23PipelineFamily::VSMShadowRasterHW);
            const auto val = ValidateM23PipelineRootSignature(vsmLayout, M23PipelineFamily::VSMShadowRasterHW);
            ok &= Check(val.Valid && val.RootDwords < MaxD3D12RootSignatureDwords && val.DescriptorSetCount <= 7u,
                        std::string(tag) + ": VSMShadowRasterHW layout must validate < 64 DWORDs (" + val.Diagnostic + ")");
        }

        // 2. Verify Cutout+WPO and 4 BuiltinMasterMaterials compile cleanly (DXIL + SPIR-V) including VSM WPO + Cutout PS stages
        const RHI::RHIShaderFormat fmt = (backend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;
        {
            for (const auto& mpath : BuiltinMasterMaterials::ListBuiltinPaths()) {
                const auto* mdoc = BuiltinMasterMaterials::FindBuiltin(mpath);
                if (!mdoc) continue;
                std::vector<RHI::RHIShaderCompileDesc> descs;
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphProgram::EnumerateCompileDescs(*mdoc, fmt, descs, &diag,
                                MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backend),
                            std::string(tag) + ": EnumerateCompileDescs failed for " + mpath + ": " + diag.Message);
                CompiledMaterialGraphProgram prog{};
                ok &= Check(MaterialGraphProgram::Compile(*mdoc, fmt, prog, &diag,
                                MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
                                MaterialGraphCompilerBackend::DXC, backend),
                            std::string(tag) + ": Builtin master '" + mpath + "' compile failed: " + diag.Message);
            }
        }

        const auto cutoutDoc = BuildCutoutGraphDoc("M_CutoutParity", false);
        const auto cutoutWpoDoc = BuildCutoutGraphDoc("M_CutoutWPO", true);
        const auto timeWpoDoc = BuildTimeWPOCasterDoc();
        {
            MaterialGraphDiagnostic diag{};
            CompiledMaterialGraphProgram cwProg{};
            ok &= Check(MaterialGraphProgram::Compile(cutoutWpoDoc, fmt, cwProg, &diag,
                            MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
                            MaterialGraphCompilerBackend::DXC, backend),
                        std::string(tag) + ": Cutout+WPO compile failed: " + diag.Message);
            ok &= Check(cwProg.VisCutoutGraphPS.IsValid() &&
                        cwProg.VisCutoutMeshGraphPS.IsValid() &&
                        cwProg.VSMWPORasterVS.IsValid() &&
                        cwProg.VSMWPOMeshMS.IsValid(),
                        std::string(tag) + ": Cutout+WPO must emit VisCutoutGraphPS, VisCutoutMeshGraphPS, VSMWPORasterVS, and VSMWPOMeshMS");
        }

        {
            MaterialGraphIR ir{};
            MaterialGraphDiagnostic valDiag{};
            ok &= Check(MaterialGraph::Validate(cutoutDoc, ir, &valDiag),
                        std::string(tag) + ": M_CutoutParity Validate failed: " + valDiag.Code + " " + valDiag.Message);
            ok &= Check(MaterialGraph::Validate(timeWpoDoc, ir, &valDiag),
                        std::string(tag) + ": M_TimeWPOCaster Validate failed: " + valDiag.Code + " " + valDiag.Message);
        }

        ok &= Check(MaterialGraph::Save(tempRoot / "materials/M_CutoutParity.kitemat", cutoutDoc), "Save M_CutoutParity");
        ok &= Check(MaterialGraph::Save(tempRoot / "materials/M_TimeWPOCaster.kitemat", timeWpoDoc), "Save M_TimeWPOCaster");

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (R) R->Shutdown();
                }
            } rGuard{ &device, &renderer };

            constexpr uint32_t kW = 256u;
            constexpr uint32_t kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M36W2Col");
            colDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M36W2Dep"))) {
                return false;
            }

            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            if (!cube) return false;
            auto cubeView = cube->CaptureView();

            auto renderAndRead = [&](const RenderWorld& w, const PerspectiveCamera& cam,
                                     const SceneRenderSettings& st, std::vector<uint32_t>& outPx,
                                     bool forceReset = false) -> bool {
                renderer.RenderWorldView(w, cam, &col, &dep, st, nullptr, {}, forceReset);
                renderer.RenderWorldView(w, cam, &col, &dep, st, nullptr, {}, false);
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

        // 3. Cutout MaterialGraph VisBuffer vs CPUForward Parity
        {
            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.0f, 3.0f });
            cam.SetPerspective(50.0f, 1.0f, 0.1f, 100.0f);

            RenderWorld cutWorld{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.0f, 0.25f, 1.0f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 2.4f;
                sun.AmbientIntensity = 0.65f;
                sun.CastsShadows = false;
                cutWorld.DirectionalLight = sun;

                // Blue opaque back wall behind cutout card
                RenderMeshInstance backInst{};
                backInst.EntityID = 10u; backInst.StableUUID = 10ull;
                backInst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -1.0f }), { 4.0f, 4.0f, 0.5f });
                backInst.PrevWorldTransform = backInst.WorldTransform;
                RenderMeshRecord backRec{};
                backRec.NativeMesh = cube;
                backRec.NativeView = cubeView;
                RenderMaterialRecord blueMat{};
                blueMat.UseMaterialGraph = true;
                blueMat.MaterialPath = BuiltinMasterMaterials::kStandardPBR;
                blueMat.GraphOverrides.push_back({ "BaseColor", RenderGraphOverrideType::Float3, { 0.05f, 0.2f, 0.95f, 1.0f } });
                cutWorld.EmplaceMeshInstance(backInst, backRec, blueMat);

                // Cutout cube in front (UV.x < 0.5 clipped to blue background, UV.x >= 0.5 opaque green)
                RenderMeshInstance frontInst{};
                frontInst.EntityID = 11u; frontInst.StableUUID = 11ull;
                frontInst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, 0.8f }), { 1.6f, 1.6f, 0.2f });
                frontInst.PrevWorldTransform = frontInst.WorldTransform;
                RenderMeshRecord frontRec{};
                frontRec.NativeMesh = cube;
                frontRec.NativeView = cubeView;
                RenderMaterialRecord cutMat{};
                cutMat.UseMaterialGraph = true;
                cutMat.MaterialPath = "materials/M_CutoutParity.kitemat";
                cutWorld.EmplaceMeshInstance(frontInst, frontRec, cutMat);
            }

            SceneRenderSettings st{};
            st.EnableClusteredLighting = true;
            st.EnableBindlessMaterials = true;
            st.EnableShadows = false;
            st.EnableSkybox = false;
            st.EnableGTAO = false;
            st.EnableSSR = false;
            st.EnableBloom = false;
            st.EnableTAA = false;
            st.EnableFXAA = false;
            st.EnableToneMapping = false;

            std::vector<uint32_t> fwdPx, visPx;
            st.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            ok &= Check(renderAndRead(cutWorld, cam, st, fwdPx, true),
                        std::string(tag) + ": Cutout CPUForward render must succeed");

            st.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            ok &= Check(renderAndRead(cutWorld, cam, st, visPx, false),
                        std::string(tag) + ": Cutout VisibilityIndexed render must succeed");

            const auto& visStats = renderer.GetLastReceiverSurfaceStats();
            const double psnrCut = ComputeImagePSNR(fwdPx, visPx);
            const auto leftSample = SampleCenterBoxAvg(visPx, kW, kH, kW / 2u - 28u, kH / 2u, 2u);
            const auto rightSample = SampleCenterBoxAvg(visPx, kW, kH, kW / 2u + 28u, kH / 2u, 2u);
            std::cout << "[INFO] " << tag << " Cutout VisBuffer: eligible=" << visStats.EligibleVisDrawCount
                      << " fallback=" << visStats.FallbackForwardDrawCount
                      << " Left(clipped->blue)=(" << int(leftSample[0]) << "," << int(leftSample[1]) << "," << int(leftSample[2]) << ")"
                      << " Right(green)=(" << int(rightSample[0]) << "," << int(rightSample[1]) << "," << int(rightSample[2]) << ")"
                      << " PSNR=" << psnrCut << " dB\n";

            ok &= Check(visStats.EligibleVisDrawCount >= 2u && visStats.FallbackForwardDrawCount == 0u,
                        std::string(tag) + ": Cutout MaterialGraph + M_StandardPBR must route through VisBuffer with 0 Forward fallbacks");
            ok &= Check(leftSample[2] > leftSample[1] + 20u && rightSample[1] > rightSample[2] + 20u,
                        std::string(tag) + ": Cutout left half must clip to blue background while right half renders opaque green");
            ok &= Check(psnrCut >= 40.0,
                        std::string(tag) + ": Cutout VisBuffer vs CPUForward PSNR must be >= 40 dB (got " + std::to_string(psnrCut) + ")");
        }

        // 4. VSM WPO Shadow Parity: time-driven MaterialGraph WPO shifts VSM shadow on floor cleanly
        {
            PerspectiveCamera cam;
            cam.SetPosition({ 1.25f, 3.2f, 3.5f });
            cam.SetRotation({ -42.0f, 0.0f, 0.0f });
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

            auto projectPixel = [&](const glm::vec3& wp) -> std::pair<uint32_t, uint32_t> {
                const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
                const float u = (clip.x / std::max(clip.w, 1e-6f)) * 0.5f + 0.5f;
                const float v = 0.5f - (clip.y / std::max(clip.w, 1e-6f)) * 0.5f;
                return {
                    static_cast<uint32_t>(std::clamp(u * kW, 2.0f, static_cast<float>(kW - 3u))),
                    static_cast<uint32_t>(std::clamp(v * kH, 2.0f, static_cast<float>(kH - 3u)))
                };
            };

            RenderWorld wpoWorld{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.05f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 3.0f;
                sun.AmbientIntensity = 0.25f;
                sun.CastsShadows = true;
                sun.MaxShadowDistance = 60.0f;
                wpoWorld.DirectionalLight = sun;

                RenderMeshRecord cubeRec{};
                cubeRec.NativeMesh = cube;
                cubeRec.NativeView = cubeView;
                RenderMaterialRecord floorMat{};
                floorMat.UseMaterialGraph = true;
                floorMat.MaterialPath = BuiltinMasterMaterials::kStandardPBR;
                floorMat.GraphOverrides.push_back({ "BaseColor", RenderGraphOverrideType::Float3, { 0.85f, 0.85f, 0.85f, 1.0f } });

                RenderMeshInstance floor{};
                floor.EntityID = 201u; floor.StableUUID = 201ull;
                floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.25f, -1.5f, -2.0f }), { 9.0f, 0.5f, 9.0f });
                floor.PrevWorldTransform = floor.WorldTransform;
                wpoWorld.EmplaceMeshInstance(floor, cubeRec, floorMat);

                RenderMaterialRecord wpoMat{};
                wpoMat.UseMaterialGraph = true;
                wpoMat.MaterialPath = "materials/M_TimeWPOCaster.kitemat";

                RenderMeshInstance caster{};
                caster.EntityID = 202u; caster.StableUUID = 202ull;
                caster.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 0.3f, -2.0f }), { 0.9f, 0.9f, 0.9f });
                caster.PrevWorldTransform = caster.WorldTransform;
                caster.MaxWPOExtent = 4.0f;
                caster.CastsShadows = true;
                wpoWorld.EmplaceMeshInstance(caster, cubeRec, wpoMat);
            }

            SceneRenderSettings vsmSt{};
            vsmSt.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            vsmSt.EnableClusteredLighting = true;
            vsmSt.EnableBindlessMaterials = true;
            vsmSt.EnableShadows = true;
            vsmSt.EnableVirtualShadowMaps = true;
            vsmSt.VSMDirectionalClipmapCount = 2u;
            vsmSt.VSMClipmap0WorldExtent = 16.0f;
            vsmSt.VSMPhysicalPoolBudgetMB = 32u;
            vsmSt.EnableSkybox = false;
            vsmSt.EnableGTAO = false;
            vsmSt.EnableSSR = false;
            vsmSt.EnableBloom = false;
            vsmSt.EnableTAA = false;
            vsmSt.EnableFXAA = false;
            vsmSt.EnableToneMapping = false;

            auto sampleLuma = [&](const std::vector<uint32_t>& px, const glm::vec3& wp) -> int {
                const auto [sx, sy] = projectPixel(wp);
                const auto c = SampleCenterBoxAvg(px, kW, kH, sx, sy, 2u);
                return static_cast<int>(c[0]) + static_cast<int>(c[1]) + static_cast<int>(c[2]);
            };

            wpoWorld.SceneTime = 0.0f;
            wpoWorld.PrevSceneTime = 0.0f;
            std::vector<uint32_t> pxT0, pxT1;
            ok &= Check(renderAndRead(wpoWorld, cam, vsmSt, pxT0, true),
                        std::string(tag) + ": VSM WPO t=0 render must succeed");

            // At t=pi/2: sin(t)*2.5 = +2.5 X shift -> shadow moves from x~0 to x~+2.5
            wpoWorld.SceneTime = 1.5707963f;
            wpoWorld.PrevSceneTime = 0.0f;
            ok &= Check(renderAndRead(wpoWorld, cam, vsmSt, pxT1, false),
                        std::string(tag) + ": VSM WPO t=1.57 render must succeed");

            const glm::vec3 probeOrigin(0.0f, -1.25f, -2.0f);
            const glm::vec3 probeShifted(2.5f, -1.25f, -2.0f);
            const int lumaOriginT0 = sampleLuma(pxT0, probeOrigin);
            const int lumaShiftT0 = sampleLuma(pxT0, probeShifted);
            const int lumaOriginT1 = sampleLuma(pxT1, probeOrigin);
            const int lumaShiftT1 = sampleLuma(pxT1, probeShifted);
            std::cout << "[INFO] " << tag << " VSM WPO Shadow Parity:"
                      << " t=0(origin=" << lumaOriginT0 << ", +2.5=" << lumaShiftT0 << ")"
                      << " t=pi/2(origin=" << lumaOriginT1 << ", +2.5=" << lumaShiftT1 << ")\n";

            ok &= Check(lumaShiftT0 > lumaOriginT0 + 80 && lumaOriginT1 > lumaShiftT1 + 80,
                        std::string(tag) + ": VSM WPO shadow must shift with animated MaterialGraph WPO displacement");
        }

        } // scope for renderer + RHI resources before DeviceGuard shutdown

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": RHIDevice must have no validation errors");
        return ok;
    }

} // namespace

int main() {
    std::cout << std::unitbuf;
    if (!Kite::JobSystem::IsInitialized()) {
        Kite::JobSystem::Init();
    }
    bool ok = true;
    ok &= Check(TestMaterialFunctionAndMastersCPU(), "TestMaterialFunctionAndMastersCPU");
    ok &= Check(RunBackendWave2Tests(Kite::RHI::RHIType::Direct3D12), "RunBackendWave2Tests(D3D12)");
    ok &= Check(RunBackendWave2Tests(Kite::RHI::RHIType::Vulkan), "RunBackendWave2Tests(Vulkan)");
    if (Kite::JobSystem::IsInitialized() && Kite::JobSystem::IsMainThread()) {
        Kite::JobSystem::Shutdown();
    }
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();
    if (!ok) {
        std::cerr << "[FAIL] KiteMaterialFunctionsAndCutoutVisTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteMaterialFunctionsAndCutoutVisTests checks passed.\n";
    return 0;
}
