#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIShader.hpp>

#ifdef KITE_HAS_EDITOR_UI
#include <Kite/MaterialInstanceEditorPanel.hpp>
#include <imgui.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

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

    std::string ReadWholeFile(const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52InstLayers_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool TestInstanceLayerStackResolutionAndPersistence() {
        bool ok = true;
        ScopedTempDir tmp("resolve");

        MaterialGraphDocument parentMaster = MaterialGraph::Create("M_ParentMaster");
        parentMaster.Identity = 77001ull;
        const auto masterPath = tmp.Root / "M_ParentMaster.kiteasset";
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialGraph::Save(masterPath, parentMaster, &diag), "Save parent master: " + diag.Message);
        const std::string masterBytesBefore = ReadWholeFile(masterPath);

        MaterialInstanceDocument inst = MaterialInstanceCodec::Create("MI_Landscape", "M_ParentMaster.kiteasset", parentMaster.Identity);
        inst.Identity = 77002ull;
        const auto instPath = tmp.Root / "MI_Landscape.kiteasset";
        std::string ioErr;
        ok &= Check(MaterialInstanceCodec::Save(instPath, inst, &ioErr), "Save initial empty instance: " + ioErr);
        const std::string instBytesBefore = ReadWholeFile(instPath);

#ifdef KITE_HAS_EDITOR_UI
        {
            MaterialInstanceEditorPanel panel;
            ok &= Check(panel.OpenFile(instPath), "Open instance in MaterialInstanceEditorPanel: " + panel.Diagnostic());
            ok &= Check(panel.IsResolvedValid(), "Initial instance resolved valid");

            const uint64_t lSoil = panel.AddLayer("builtin://layers/ML_Soil", "", "Soil");
            const uint64_t lGrass = panel.AddLayer("builtin://layers/ML_Grass", "builtin://blends/MLB_HeightLerpRNM", "Grass");
            const uint64_t lWet = panel.AddLayer("builtin://layers/ML_Wetness", "builtin://blends/MLB_WeightBlend", "Wetness");
            ok &= Check(lSoil != 0ull && lGrass != 0ull && lWet != 0ull, "Added Soil/Grass/Wetness stack");
            ok &= Check(lSoil != lGrass && lGrass != lWet, "LayerIDs are unique");
            ok &= Check(panel.IsResolvedValid(), "Soil/Grass/Wetness stack resolves valid: " + panel.Diagnostic());
            ok &= Check(!panel.PinnedDependencies().empty(), "Panel pins layer/blend/parent dependencies while open");

            // Scoped overrides by (LayerID, ParamName)
            const MaterialValue soilColor = MakeVal(MaterialValueType::Float3, { 0.42f, 0.28f, 0.16f });
            const MaterialValue wetRough = MakeVal(MaterialValueType::Float, { 0.03f });
            ok &= Check(panel.SetLayerScalarOverride(lSoil, "BaseColor", soilColor), "Set Soil BaseColor");
            ok &= Check(panel.SetLayerScalarOverride(lWet, "Roughness", wetRough), "Set Wetness Roughness");
            ok &= Check(panel.SetBlendScalarOverride(lGrass, "BlendAlpha", MakeVal(MaterialValueType::Float, { 0.65f })), "Set Grass BlendAlpha");

            const std::string permBeforeValueOnlyEdit = panel.Resolved().PermutationKey;
            ok &= Check(panel.SetLayerScalarOverride(lWet, "Roughness", MakeVal(MaterialValueType::Float, { 0.05f })), "Edit Wetness Roughness value only");
            ok &= Check(panel.Resolved().PermutationKey == permBeforeValueOnlyEdit,
                        "Value-only edit preserves PermutationKey so variant is reused");

            // Mask change alters static permutation key
            ok &= Check(panel.SetLayerMaskTexture(lGrass, "textures/splat_mask.png", "G"), "Set Grass mask texture & channel");
            ok &= Check(panel.Resolved().PermutationKey != permBeforeValueOnlyEdit,
                        "Mask attachment changes PermutationKey");

            // Reorder layers: Move Wetness (idx 2) -> idx 1, verify stable IDs and scoped overrides stay bound to Wetness
            ok &= Check(panel.MoveLayer(2u, 1u), "Move Wetness from idx 2 to idx 1");
            ok &= Check(panel.Document().LayerStack.size() >= 3u &&
                        panel.Document().LayerStack[1].LayerID == lWet &&
                        panel.Document().LayerStack[1].LayerScalarOverrides.contains("Roughness") &&
                        panel.Document().LayerStack[1].LayerScalarOverrides.at("Roughness") == MakeVal(MaterialValueType::Float, { 0.05f }),
                        "LayerID and overrides move with layer independently of position");
            ok &= Check(panel.Resolved().PermutationKey != permBeforeValueOnlyEdit,
                        "Layer reorder changes PermutationKey");

            // Duplicate Soil (repeated reference to ML_Soil) and edit independently
            const uint64_t lSoilDup = panel.DuplicateLayer(lSoil);
            ok &= Check(lSoilDup != 0ull && lSoilDup != lSoil, "DuplicateLayer allocates fresh stable LayerID");
            const MaterialValue dupSoilColor = MakeVal(MaterialValueType::Float3, { 0.11f, 0.07f, 0.04f });
            ok &= Check(panel.SetLayerScalarOverride(lSoilDup, "BaseColor", dupSoilColor), "Edit duplicated Soil independently");
            ok &= Check(panel.Document().LayerStack.size() >= 1u &&
                        panel.Document().LayerStack[0].LayerScalarOverrides.contains("BaseColor") &&
                        panel.Document().LayerStack[0].LayerScalarOverrides.at("BaseColor") == soilColor,
                        "Original Soil layer override preserved after editing duplicate");
            const std::string kSoil = MakeScopedLayerParam(lSoil, "BaseColor");
            const std::string kSoilDup = MakeScopedLayerParam(lSoilDup, "BaseColor");
            ok &= Check(panel.Resolved().EffectiveScalarOverrides.contains(kSoil) &&
                        panel.Resolved().EffectiveScalarOverrides.at(kSoil) == soilColor &&
                        panel.Resolved().EffectiveScalarOverrides.contains(kSoilDup) &&
                        panel.Resolved().EffectiveScalarOverrides.at(kSoilDup) == dupSoilColor,
                        "Both repeated ML_Soil instances resolve independent scoped overrides");

            // Exercise actual ImGui rendering across Details and Layer Parameters tabs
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

            // Undo & Redo
            const auto afterDupEdit = panel.Document();
            ok &= Check(panel.Undo(), "Undo duplicated Soil edit");
            ok &= Check(panel.Document() != afterDupEdit, "Undo reverted duplicated Soil edit");
            ok &= Check(panel.Redo(), "Redo duplicated Soil edit");
            ok &= Check(panel.Document() == afterDupEdit, "Redo restored duplicated Soil edit");

            // Save & verify saved-file diff + unchanged parent + reload
            std::string saveErr;
            ok &= Check(panel.Save(&saveErr), "Save modified layered instance: " + saveErr);
            ok &= Check(!panel.IsDirty(), "Panel is clean after Save()");

            const std::string instBytesAfter = ReadWholeFile(instPath);
            const std::string masterBytesAfter = ReadWholeFile(masterPath);
            ok &= Check(instBytesAfter != instBytesBefore, "Saved instance file differs on disk");
            ok &= Check(instBytesAfter.find("LayerStack") != std::string::npos &&
                        instBytesAfter.find("ML_Grass") != std::string::npos,
                        "Saved instance file contains LayerStack entries");
            ok &= Check(masterBytesAfter == masterBytesBefore, "Parent master file on disk is byte-identical / untouched");

            MaterialInstanceEditorPanel reloadedPanel;
            ok &= Check(reloadedPanel.OpenFile(instPath), "Reload saved layered instance: " + reloadedPanel.Diagnostic());
            ok &= Check(reloadedPanel.Document() == afterDupEdit, "Reloaded document matches saved LayerStack state");
            ok &= Check(reloadedPanel.Resolved().HasLayerStack &&
                        reloadedPanel.Resolved().EffectiveLayerStack.size() == 4u,
                        "Reloaded instance resolves all 4 layers cleanly");

            // Backend distinction in static variant key
            const std::string dxKey = MaterialInstanceResolver::ComputeStaticVariantKey(reloadedPanel.Resolved(), "DX12");
            const std::string vkKey = MaterialInstanceResolver::ComputeStaticVariantKey(reloadedPanel.Resolved(), "Vulkan");
            ok &= Check(dxKey != vkKey, "ComputeStaticVariantKey includes backend distinction");

            // Verify compiled shaders for resolved layered instance on DXIL and SPIR-V
            auto& compiler = RHI::RHIShaderCompiler::Get();
            ok &= Check(compiler.Init(), "Init RHIShaderCompiler");
            CompiledMaterialGraphProgram dxil{};
            ok &= Check(MaterialGraphProgram::Compile(reloadedPanel.Resolved().EffectiveMasterGraph, RHI::RHIShaderFormat::DXIL, dxil, &diag),
                        "Compile reloaded layered instance DXIL: " + diag.Message);
            CompiledMaterialGraphProgram spirv{};
            ok &= Check(MaterialGraphProgram::Compile(reloadedPanel.Resolved().EffectiveMasterGraph, RHI::RHIShaderFormat::SPIRV, spirv, &diag),
                        "Compile reloaded layered instance SPIR-V: " + diag.Message);
            ok &= Check(dxil.Fragment.IsValid() && spirv.Fragment.IsValid(), "Both DXIL & SPIR-V fragments compiled");

            reloadedPanel.Clear();
            ok &= Check(reloadedPanel.PinnedDependencies().empty(), "Closing/clearing panel releases pinned dependencies");
        }
#else
        ok &= Check(false, "KITE_HAS_EDITOR_UI required for MaterialInstanceEditorPanel UI verification");
#endif
        return ok;
    }

    bool TestChildInheritanceWithoutParentMutation() {
        bool ok = true;
        ScopedTempDir tmp("inherit");

        MaterialGraphDocument master = MaterialGraph::Create("M_Base");
        master.Identity = 78001ull;
        ok &= Check(MaterialGraph::Save(tmp.Root / "M_Base.kiteasset", master), "Save base master");

        MaterialInstanceDocument parentInst = MaterialInstanceCodec::Create("MI_Parent", "M_Base.kiteasset", master.Identity);
        parentInst.Identity = 78002ull;
        parentInst.LayerStack = {
            { 10u, "BaseSoil", true, "builtin://layers/ML_Soil", "", "", "R",
              { { "Roughness", MakeVal(MaterialValueType::Float, { 0.80f }) } } },
            { 11u, "TopGrass", true, "builtin://layers/ML_Grass", "builtin://blends/MLB_WeightBlend", "", "R",
              { { "Roughness", MakeVal(MaterialValueType::Float, { 0.60f }) } } }
        };
        const auto parentPath = tmp.Root / "MI_Parent.kiteasset";
        ok &= Check(MaterialInstanceCodec::Save(parentPath, parentInst), "Save parent instance");
        const std::string parentDiskBefore = ReadWholeFile(parentPath);

        MaterialInstanceDocument childInst = MaterialInstanceCodec::Create("MI_Child", "MI_Parent.kiteasset", parentInst.Identity);
        childInst.Identity = 78003ull;
        // Override only TopGrass (ID 11) roughness while keeping BaseSoil inherited from parent
        childInst.LayerStack = {
            { 10u, "BaseSoil", true, "builtin://layers/ML_Soil", "", "", "R" },
            { 11u, "TopGrass", true, "builtin://layers/ML_Grass", "builtin://blends/MLB_WeightBlend", "", "R",
              { { "Roughness", MakeVal(MaterialValueType::Float, { 0.25f }) } } }
        };
        const auto childPath = tmp.Root / "MI_Child.kiteasset";
        ok &= Check(MaterialInstanceCodec::Save(childPath, childInst), "Save child instance");

        ResolvedMaterialInstance resolvedChild{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialInstanceResolver::ResolveFromPath(childPath, resolvedChild, &diag),
                    "Resolve child layered instance: " + diag.Message);
        ok &= Check(resolvedChild.EffectiveScalarOverrides.at("Layer_10__Roughness") == MakeVal(MaterialValueType::Float, { 0.80f }),
                    "Child inherits parent's Layer #10 Roughness override");
        ok &= Check(resolvedChild.EffectiveScalarOverrides.at("Layer_11__Roughness") == MakeVal(MaterialValueType::Float, { 0.25f }),
                    "Child overrides Layer #11 Roughness independently");
        ok &= Check(ReadWholeFile(parentPath) == parentDiskBefore,
                    "Resolving and overriding child never mutates parent instance file");
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestInstanceLayerStackResolutionAndPersistence();
    ok &= TestChildInheritanceWithoutParentMutation();

    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
        RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "M52InstanceLayerStackTests FAILED\n";
        return 1;
    }
    std::cout << "M52InstanceLayerStackTests PASSED\n";
    return 0;
}
