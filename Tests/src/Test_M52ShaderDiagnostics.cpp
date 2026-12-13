#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#ifdef KITE_HAS_EDITOR_UI
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <imgui.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace Kite;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    MaterialValue MakeVal(MaterialValueType t, std::initializer_list<float> c) {
        MaterialValue v{};
        v.Type = t;
        v.Components.assign(c.begin(), c.end());
        return v;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52ShaderDiag_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "textures", ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteSolidTGA(const std::filesystem::path& path, uint8_t r, uint8_t g, uint8_t b) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        uint8_t header[18]{};
        header[2] = 2u;
        header[12] = 4u;
        header[14] = 4u;
        header[16] = 32u;
        header[17] = 8u;
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        const uint8_t bgra[4] = { b, g, r, 255u };
        for (int i = 0; i < 16; ++i) out.write(reinterpret_cast<const char*>(bgra), sizeof(bgra));
        return out.good();
    }

    MaterialGraphDocument BuildVariantA_SimpleOpaque() {
        MaterialGraphDocument doc = MaterialGraph::Create("M_VariantA_SimpleOpaque");
        doc.Identity = 810001ull;
        doc.SurfaceType = "Opaque";

        MaterialGraphNode bc{};
        bc.ID = 2u;
        bc.Type = "Constant";
        bc.Properties = { { "value", MakeVal(MaterialValueType::Float3, { 0.4f, 0.6f, 0.8f }) } };
        bc.Outputs = { { "value", MaterialValueType::Float3, {} } };
        doc.Nodes.push_back(bc);
        doc.Connections.push_back({ { 2u, "value" }, { 1u, "BaseColor" } });
        return doc;
    }

    MaterialGraphDocument BuildVariantB_MultiTexTransparent(const std::string& texA, const std::string& texB) {
        MaterialGraphDocument doc = MaterialGraph::Create("M_VariantB_MultiTexTransparent");
        doc.Identity = 810002ull;
        doc.SurfaceType = "Transparent";
        doc.DepthWrite = false;

        // Extend master output signature to sigOpticalRefraction so Opacity is valid on Transparent
        doc.Nodes[0].Inputs = {
            { "BaseColor", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} },
            { "Metallic", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "Roughness", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.5f }), {} },
            { "Normal", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f }), {} },
            { "Emission", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }), {} },
            { "AO", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} },
            { "Clearcoat", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "ClearcoatRoughness", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.04f }), {} },
            { "Anisotropy", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "AnisotropyRotation", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "SheenColor", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }), {} },
            { "SheenRoughness", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { -1.0f }), {} },
            { "SubsurfaceColor", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }), {} },
            { "SubsurfaceRadius", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "AbsorptionColor", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f }), {} },
            { "IOR", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.5f }), {} },
            { "Dispersion", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "Opacity", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.8f }), {} },
            { "RefractionStrength", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "Thickness", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.1f }), {} },
            { "RefractionTint", MaterialValueType::Float3, MakeVal(MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f }), {} }
        };

        MaterialGraphNode uv{};
        uv.ID = 2u;
        uv.Type = "InputUV";
        uv.Outputs = { { "uv", MaterialValueType::Float2, {} } };

        MaterialGraphNode sampleA{};
        sampleA.ID = 3u;
        sampleA.Type = "SampleTexture2D";
        sampleA.Properties = {
            { "texturePath", texA },
            { "colorSpace", std::string("sRGB") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("Error") }
        };
        sampleA.Inputs = { { "uv", MaterialValueType::Float2, MakeVal(MaterialValueType::Float2, { 0.0f, 0.0f }), {} } };
        sampleA.Outputs = {
            { "rgba", MaterialValueType::Float4, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "a", MaterialValueType::Float, {} }
        };

        MaterialGraphNode sampleB = sampleA;
        sampleB.ID = 4u;
        sampleB.Properties[0] = { "texturePath", texB };
        sampleB.Properties[1] = { "colorSpace", std::string("Linear") };

        MaterialGraphNode splitB{};
        splitB.ID = 5u;
        splitB.Type = "Split";
        splitB.Inputs = { { "in", MaterialValueType::Float4, MakeVal(MaterialValueType::Float4, { 0.5f, 0.5f, 0.5f, 1.0f }), {} } };
        splitB.Outputs = {
            { "r", MaterialValueType::Float, {} },
            { "g", MaterialValueType::Float, {} },
            { "b", MaterialValueType::Float, {} },
            { "a", MaterialValueType::Float, {} }
        };

        doc.Nodes.push_back(uv);
        doc.Nodes.push_back(sampleA);
        doc.Nodes.push_back(sampleB);
        doc.Nodes.push_back(splitB);
        doc.Connections = {
            { { 2u, "uv" }, { 3u, "uv" } },
            { { 2u, "uv" }, { 4u, "uv" } },
            { { 4u, "rgba" }, { 5u, "in" } },
            { { 3u, "rgb" }, { 1u, "BaseColor" } },
            { { 5u, "r" }, { 1u, "Roughness" } },
            { { 3u, "a" }, { 1u, "Opacity" } }
        };
        return doc;
    }

    struct ExpectedLayoutCounts {
        uint32_t Textures = 0u;
        uint32_t Samplers = 0u;
        uint32_t CBVs = 0u;
        uint32_t Storage = 0u;
        uint32_t Sets = 0u;
        uint32_t RootDwords = 0u;
    };

    ExpectedLayoutCounts ComputeExpectedLayout(const RHI::RHIShaderReflection& refl) {
        ExpectedLayoutCounts out{};
        uint32_t maxSpace = 0u;
        for (const auto& r : refl.Resources) {
            maxSpace = std::max(maxSpace, r.Space + 1u);
            switch (r.Type) {
                case RHI::RHIResourceType::Texture: ++out.Textures; break;
                case RHI::RHIResourceType::Sampler: ++out.Samplers; break;
                case RHI::RHIResourceType::ConstantBuffer: ++out.CBVs; break;
                case RHI::RHIResourceType::StorageTexture:
                case RHI::RHIResourceType::StructuredBuffer:
                case RHI::RHIResourceType::StorageBuffer: ++out.Storage; break;
                default: break;
            }
        }
        const auto layout = refl.BuildPipelineLayoutDesc(maxSpace);
        out.Sets = static_cast<uint32_t>(layout.DescriptorSets.size());
        out.RootDwords = ComputeAutoPipelineLayoutRootDwords(layout);
        return out;
    }

} // namespace

int main() {
    bool ok = true;
    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
        std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
    auto& compiler = RHI::RHIShaderCompiler::Get();
    ok &= Check(compiler.Init(), "Init RHIShaderCompiler");

    // Verify missing/empty bytecode reports explicit unavailable flags
    {
        const RHI::RHIShaderBytecode empty{};
        const auto emptyStats = RHI::RHIShaderCompiler::InspectBytecodeStats(empty);
        ok &= Check(!emptyStats.InstructionStatsAvailable &&
                    !emptyStats.TempRegisterCountAvailable &&
                    !emptyStats.InputParameterCountAvailable &&
                    emptyStats.BytecodeBytes == 0u,
                    "Empty bytecode marks all compiler counters as unavailable");
    }

#ifdef KITE_HAS_EDITOR_UI
    ScopedTempDir tmp("variants");
    const std::string texAPath = "textures/albedo.tga";
    const std::string texBPath = "textures/rough.tga";
    ok &= Check(WriteSolidTGA(tmp.Root / texAPath, 200, 120, 80), "Write albedo.tga");
    ok &= Check(WriteSolidTGA(tmp.Root / texBPath, 140, 140, 140), "Write rough.tga");

    struct AssetDirGuard {
        std::filesystem::path Prev = FileSystem::GetAssetDirectory();
        explicit AssetDirGuard(const std::filesystem::path& p) { FileSystem::SetAssetDirectory(p); }
        ~AssetDirGuard() { FileSystem::SetAssetDirectory(Prev); }
    } assetGuard(tmp.Root);

    MaterialGraphStudioPanel panel;
    // Uncompiled state checks
    {
        const auto uncompiledStats = panel.ComputeCurrentShaderStats();
        ok &= Check(!uncompiledStats.HasCompiledProgram &&
                    !uncompiledStats.ActiveLayout.Available &&
                    !uncompiledStats.FragmentStats.InstructionStatsAvailable &&
                    !uncompiledStats.MeasuredTimingsAvailable,
                    "Uncompiled panel reports unavailable layout, compiler counters, and measured timings");
    }

    const MaterialGraphDocument docA = BuildVariantA_SimpleOpaque();
    const MaterialGraphDocument docB = BuildVariantB_MultiTexTransparent(texAPath, texBPath);

    for (RHI::RHIShaderFormat fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
        const std::string fmtTag = RHI::RHIShaderCompiler::FormatToString(fmt);
        const bool isDXIL = (fmt == RHI::RHIShaderFormat::DXIL);

        // Compile & inspect Variant A
        ok &= Check(panel.OpenSeededDocument(docA, "VariantA"), "Open VariantA");
        ok &= Check(panel.Apply(fmt), fmtTag + " Apply VariantA succeeded");
        const auto statsA = panel.ComputeCurrentShaderStats();
        const auto& progAOpt = panel.LastCompiledProgram();
        ok &= Check(progAOpt.has_value(), fmtTag + " VariantA LastCompiledProgram populated");
        if (progAOpt.has_value()) {
            const auto& progA = *progAOpt;
            ok &= Check(statsA.HasCompiledProgram, fmtTag + " VariantA HasCompiledProgram");
            ok &= Check(statsA.FragmentBytecodeBytes == progA.Fragment.GetSize() && statsA.FragmentBytecodeBytes > 0u,
                        fmtTag + " VariantA FragmentBytecodeBytes matches compiled bytecode");
            ok &= Check(statsA.VertexBytecodeBytes == progA.Vertex.GetSize() && statsA.VertexBytecodeBytes > 0u,
                        fmtTag + " VariantA VertexBytecodeBytes matches compiled bytecode");
            ok &= Check(statsA.VisBufferEligible && statsA.VisEvalBytecodeBytes == progA.VisMaterialEvalCS.GetSize() &&
                        statsA.VisEvalBytecodeBytes > 0u,
                        fmtTag + " VariantA selects VisBuffer Compute path with exact VisCS size");
            ok &= Check(statsA.ActiveVariantLabel == "VisBuffer Compute",
                        fmtTag + " VariantA ActiveVariantLabel == VisBuffer Compute");

            const auto expectedActiveA = ComputeExpectedLayout(progA.VisMaterialEvalReflection);
            ok &= Check(statsA.ActiveLayout.Available &&
                        statsA.ActiveLayout.ReflectedTextures == expectedActiveA.Textures &&
                        statsA.ActiveLayout.ReflectedSamplers == expectedActiveA.Samplers &&
                        statsA.ActiveLayout.ReflectedConstantBuffers == expectedActiveA.CBVs &&
                        statsA.ActiveLayout.ReflectedStorageResources == expectedActiveA.Storage &&
                        statsA.ActiveLayout.DescriptorSetCount == expectedActiveA.Sets &&
                        statsA.ActiveLayout.RootSignatureDwords == expectedActiveA.RootDwords &&
                        statsA.ActiveLayout.RootSignatureDwords <= 64u,
                        fmtTag + " VariantA reflected ActiveLayout matches VisMaterialEvalReflection + BuildPipelineLayoutDesc");

            const auto expectedFwdA = ComputeExpectedLayout(progA.Reflection);
            ok &= Check(statsA.ForwardLayout.Available &&
                        statsA.ForwardLayout.RootSignatureDwords == expectedFwdA.RootDwords &&
                        statsA.ForwardLayout.DescriptorSetCount == expectedFwdA.Sets,
                        fmtTag + " VariantA ForwardLayout matches Fragment/Vertex RHIShaderReflection");

            ok &= Check(statsA.FragmentStats.InstructionStatsAvailable && statsA.FragmentStats.InstructionCount > 0u &&
                        statsA.FragmentStats.InputParameterCountAvailable &&
                        statsA.FragmentStats.TempRegisterCountAvailable == isDXIL,
                        fmtTag + " VariantA FragmentStats compiler counters and TempRegisterCount availability accurate");
            ok &= Check(statsA.VisEvalStats.InstructionStatsAvailable && statsA.VisEvalStats.InstructionCount > 0u,
                        fmtTag + " VariantA VisEvalStats compiler counters populated");
            ok &= Check(!statsA.MeasuredTimingsAvailable,
                        fmtTag + " VariantA MeasuredTimingsAvailable == false without preview render");
            std::cout << "[DIAG] " << fmtTag << " A: active=" << statsA.ActiveVariantLabel
                      << " fwdTex=" << statsA.ForwardLayout.ReflectedTextures
                      << " fwdSmp=" << statsA.ForwardLayout.ReflectedSamplers
                      << " actTex=" << statsA.ActiveLayout.ReflectedTextures
                      << " actDwords=" << statsA.ActiveLayout.RootSignatureDwords
                      << " psInstr=" << statsA.FragmentStats.InstructionCount
                      << " psTexOps=" << statsA.FragmentStats.TextureSampleInstructions
                      << " tempReg=" << statsA.FragmentStats.TempRegisterCount
                      << " visCS=" << statsA.VisEvalBytecodeBytes << "\n";
        }

        // Compile & inspect Variant B
        ok &= Check(panel.OpenSeededDocument(docB, "VariantB"), "Open VariantB");
        ok &= Check(panel.Apply(fmt), fmtTag + " Apply VariantB succeeded");
        const auto statsB = panel.ComputeCurrentShaderStats();
        const auto& progBOpt = panel.LastCompiledProgram();
        ok &= Check(progBOpt.has_value(), fmtTag + " VariantB LastCompiledProgram populated");
        if (progBOpt.has_value()) {
            const auto& progB = *progBOpt;
            std::cout << "[DIAG] " << fmtTag << " B: active=" << statsB.ActiveVariantLabel
                      << " fwdTex=" << statsB.ForwardLayout.ReflectedTextures
                      << " fwdSmp=" << statsB.ForwardLayout.ReflectedSamplers
                      << " actTex=" << statsB.ActiveLayout.ReflectedTextures
                      << " actDwords=" << statsB.ActiveLayout.RootSignatureDwords
                      << " psInstr=" << statsB.FragmentStats.InstructionCount
                      << " psTexOps=" << statsB.FragmentStats.TextureSampleInstructions
                      << " tempReg=" << statsB.FragmentStats.TempRegisterCount
                      << " visCS=" << statsB.VisEvalBytecodeBytes << "\n";
            ok &= Check(!statsB.VisBufferEligible && statsB.VisEvalBytecodeBytes == 0u,
                        fmtTag + " VariantB Transparent multi-tex falls back out of VisBuffer Compute");
            ok &= Check(statsB.ActiveVariantLabel != "VisBuffer Compute",
                        fmtTag + " VariantB ActiveVariantLabel reflects non-VisBuffer route");
            ok &= Check(statsB.FragmentBytecodeBytes == progB.Fragment.GetSize() && statsB.FragmentBytecodeBytes > 0u,
                        fmtTag + " VariantB FragmentBytecodeBytes matches compiled bytecode");

            const auto& activeReflB = (statsB.BindlessEligible && !progB.BindlessReflection.Resources.empty())
                ? progB.BindlessReflection : progB.Reflection;
            const auto expectedActiveB = ComputeExpectedLayout(activeReflB);
            ok &= Check(statsB.ActiveLayout.Available &&
                        statsB.ActiveLayout.ReflectedTextures == expectedActiveB.Textures &&
                        statsB.ActiveLayout.ReflectedSamplers == expectedActiveB.Samplers &&
                        statsB.ActiveLayout.DescriptorSetCount == expectedActiveB.Sets &&
                        statsB.ActiveLayout.RootSignatureDwords == expectedActiveB.RootDwords &&
                        statsB.ActiveLayout.RootSignatureDwords <= 64u,
                        fmtTag + " VariantB reflected ActiveLayout matches compiled reflection + BuildPipelineLayoutDesc");

            ok &= Check(statsB.ForwardLayout.ReflectedSamplers > statsA.ForwardLayout.ReflectedSamplers &&
                        statsB.ForwardLayout.ReflectedTextures >= statsA.ForwardLayout.ReflectedTextures &&
                        statsB.ActiveLayout.ReflectedTextures != statsA.ActiveLayout.ReflectedTextures &&
                        statsB.ActiveLayout.RootSignatureDwords != statsA.ActiveLayout.RootSignatureDwords,
                        fmtTag + " VariantB ForwardLayout samplers and ActiveLayout resource/root DWORD counts reflect variant switch");
            ok &= Check(statsB.FragmentStats.InstructionStatsAvailable &&
                        statsB.FragmentStats.InstructionCount > 0u &&
                        statsB.FragmentStats.TextureSampleInstructions > 0u &&
                        statsB.FragmentStats.TempRegisterCountAvailable == isDXIL,
                        fmtTag + " VariantB FragmentStats reports valid compiler instruction/tex counters and honest TempReg availability");
        }
    }

    // Exercise ImGui Graph Inspector rendering headless
    {
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 720.0f);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels = nullptr;
        int pw = 0, ph = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &pw, &ph);
        ImGui::NewFrame();
        bool open = true;
        panel.SetOpen(true);
        panel.OnImGuiRender(&open);
        ImGui::Render();
        ImGui::DestroyContext(ctx);
    }

    panel.Shutdown();
#else
    ok &= Check(false, "KITE_HAS_EDITOR_UI required for MaterialGraphStudioPanel diagnostics checks");
#endif

    if (compiler.IsInitialized()) {
        compiler.Shutdown();
    }
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "M52ShaderDiagnosticsTests FAILED\n";
        return 1;
    }
    std::cout << "M52ShaderDiagnosticsTests PASSED\n";
    return 0;
}
