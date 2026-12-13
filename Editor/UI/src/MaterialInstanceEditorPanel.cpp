#include <Kite/MaterialInstanceEditorPanel.hpp>

#include <Kite/Components.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphResources.hpp>
#include <Kite/Path.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/Types.hpp>

#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "PreviewShadowView.hpp"

namespace Kite {
    namespace {
        enum class InstanceParamGroup : uint8_t {
            Albedo = 0,
            Normal = 1,
            Surface = 2,
            Relief = 3,
            GlobalMPC = 4,
            Advanced = 5
        };

        struct ReliefScalarSpec {
            std::string_view Name;
            float MinValue;
            float MaxValue;
            bool IsInteger;
            const char* Format;
        };

        constexpr std::array<ReliefScalarSpec, 7> kReliefScalarSpecs{{
            {"HeightScale",            MaterialParameterBounds::MinHeightScale,            MaterialParameterBounds::MaxHeightScale,            false, "%.3f"},
            {"ParallaxMinSteps",       float(MaterialParameterBounds::MinParallaxSteps), float(MaterialParameterBounds::MaxParallaxSteps), true,  "%.0f"},
            {"ParallaxMaxSteps",       float(MaterialParameterBounds::MinParallaxSteps), float(MaterialParameterBounds::MaxParallaxSteps), true,  "%.0f"},
            {"ParallaxReferencePlane", MaterialParameterBounds::MinParallaxReferencePlane, MaterialParameterBounds::MaxParallaxReferencePlane, false, "%.2f"},
            {"POMSelfShadowStrength",  MaterialParameterBounds::MinPOMSelfShadowStrength,  MaterialParameterBounds::MaxPOMSelfShadowStrength,  false, "%.2f"},
            {"DisplacementMagnitude",  MaterialParameterBounds::MinDisplacementMagnitude,  MaterialParameterBounds::MaxDisplacementMagnitude,  false, "%.3f"},
            {"DisplacementCenter",     MaterialParameterBounds::MinDisplacementCenter,     MaterialParameterBounds::MaxDisplacementCenter,     false, "%.2f"},
        }};

        const ReliefScalarSpec* FindReliefScalarSpec(std::string_view name) noexcept {
            for (const auto& spec : kReliefScalarSpecs) {
                if (spec.Name == name) return &spec;
            }
            return nullptr;
        }

        std::string ToLowerAscii(std::string_view s) {
            std::string out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        InstanceParamGroup ClassifyParamGroup(std::string_view name) noexcept {
            if (FindReliefScalarSpec(name) != nullptr) return InstanceParamGroup::Relief;
            const std::string lower = ToLowerAscii(name);
            if (lower.find("height") != std::string::npos ||
                lower.find("parallax") != std::string::npos ||
                lower.find("pom") != std::string::npos ||
                lower.find("displace") != std::string::npos ||
                lower.find("pixeldepthoffset") != std::string::npos) {
                return InstanceParamGroup::Relief;
            }
            if (lower.find("mpc") != std::string::npos ||
                lower.find("collection") != std::string::npos ||
                lower.find("global") != std::string::npos ||
                lower.find("weather") != std::string::npos) {
                return InstanceParamGroup::GlobalMPC;
            }
            if (lower.find("normal") != std::string::npos ||
                lower.find("detail") != std::string::npos) {
                return InstanceParamGroup::Normal;
            }
            if (lower.find("albedo") != std::string::npos ||
                lower.find("basecolor") != std::string::npos ||
                lower == "color" ||
                lower.find("uv") != std::string::npos ||
                lower.find("tiling") != std::string::npos ||
                lower.find("offset") != std::string::npos) {
                return InstanceParamGroup::Albedo;
            }
            if (lower.find("roughness") != std::string::npos ||
                lower.find("metallic") != std::string::npos ||
                lower.find("specular") != std::string::npos ||
                lower.find("microshadow") != std::string::npos ||
                lower.find("ao") != std::string::npos ||
                lower.find("orm") != std::string::npos ||
                lower.find("emiss") != std::string::npos ||
                lower.find("clearcoat") != std::string::npos ||
                lower.find("anisotrop") != std::string::npos ||
                lower.find("sheen") != std::string::npos ||
                lower.find("subsurface") != std::string::npos ||
                lower.find("absorption") != std::string::npos ||
                lower.find("refract") != std::string::npos ||
                lower.find("opacity") != std::string::npos ||
                lower == "ior" ||
                lower == "dispersion") {
                return InstanceParamGroup::Surface;
            }
            return InstanceParamGroup::Advanced;
        }

        bool ConfigureHeadlessInstancePreviewTargets(
            std::shared_ptr<RHI::RHIViewTargets>& targets,
            uint32_t width,
            uint32_t height,
            const SceneRenderSettings& settings) {
            const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
                .ResolveSettings(settings);
            const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, nullptr);
            ViewTargetContract::ViewTargetPolicyInput targetInput;
            targetInput.Width = width;
            targetInput.Height = height;
            targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            targetInput.EnableDepth = true;
            targetInput.OwnPrimary = true;
            targetInput.IsSubCapture = false;
            targetInput.WantsSubsurface = false;
            const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
            if (!targets || !targets->IsValid() || targets->GetDesc() != targetDesc) {
                auto candidate = std::make_shared<RHI::RHIViewTargets>();
                bool ok = false;
                auto configFn = [&] { ok = candidate->Configure(targetDesc); };
                if (!ImGuiLayer::ExecuteOnActiveOwnerThread(configFn)) {
                    ok = candidate->Configure(targetDesc);
                }
                if (!ok) {
                    return false;
                }
                targets = std::move(candidate);
            }
            return true;
        }
    } // namespace

    MaterialInstanceEditorPanel::~MaterialInstanceEditorPanel() {
        Shutdown();
    }

    void MaterialInstanceEditorPanel::InitRHI(ImGuiLayer* imguiLayer) {
        m_ImGuiLayer = imguiLayer;
        if (m_ImGuiLayer && RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_PreviewRHIViewport) {
                m_PreviewRHIViewport = std::make_unique<RHIViewportDescriptor>();
            }
            RHIViewportDesc desc{};
            desc.Width = m_PreviewWidth;
            desc.Height = m_PreviewHeight;
            desc.EnableDepth = true;
            desc.DebugName = "MaterialInstanceEditorPreviewViewport";
            m_PreviewRHIViewport->Init(m_ImGuiLayer, desc);
        }
        m_PreviewSceneDirty = true;
    }

    void MaterialInstanceEditorPanel::Shutdown() {
        RetirePreviewShadows(this);
        m_PreviewEntity = {};
        m_PreviewLight = {};
        m_PreviewRimLight = {};
        m_PreviewSky = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
        if (m_PreviewRHIViewport) {
            m_PreviewRHIViewport->Shutdown();
            m_PreviewRHIViewport.reset();
        }
        m_HeadlessPreviewTargets.reset();
        m_PreviewGeneration.reset();
        m_PreviewGenerationKey.clear();
        ReleasePinnedDependencies();
        m_ImGuiLayer = nullptr;
        m_PreviewSceneDirty = true;
    }

    bool MaterialInstanceEditorPanel::OpenFile(const std::filesystem::path& path) {
        MaterialInstanceDocument loaded;
        MaterialGraphDiagnostic diag;
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(path);
        const std::filesystem::path targetPath = resolved.empty() ? path : resolved;
        if (!MaterialInstanceCodec::Load(targetPath, loaded, &diag)) {
            m_Diagnostic = diag.Code.empty() ? diag.Message : (diag.Code + ": " + diag.Message);
            m_Loaded = false;
            m_ResolvedValid = false;
            return false;
        }
        SetDocument(loaded, targetPath, nullptr);
        m_Open = true;
        return true;
    }

    void MaterialInstanceEditorPanel::SetDocument(const MaterialInstanceDocument& doc,
                                                  std::optional<std::filesystem::path> filePath,
                                                  const MaterialInstanceLookupFn& lookupFn) {
        m_Document = doc;
        m_SavedDocument = doc;
        m_LookDevConfig.Mapping = {};
        m_FilePath = std::move(filePath);
        m_LookupFn = lookupFn;
        m_UndoStack.clear();
        m_RedoStack.clear();
        ReleasePinnedDependencies();
        m_PreviewGeneration.reset();
        m_PreviewGenerationKey.clear();
        m_PreviewSceneDirty = true;
        m_PreviewRenderDirty = true;
        m_HasValidPreviewFrame = false;
        m_PreviewHistoryReset = true;
        m_Loaded = true;
        RefreshResolved();
    }

    void MaterialInstanceEditorPanel::Clear() {
        m_Loaded = false;
        m_ResolvedValid = false;
        m_FilePath.reset();
        m_Document = {};
        m_SavedDocument = {};
        m_Resolved = {};
        m_Diagnostic.clear();
        m_UndoStack.clear();
        m_RedoStack.clear();
        ReleasePinnedDependencies();
        m_PreviewGeneration.reset();
        m_PreviewGenerationKey.clear();
        m_PreviewSceneDirty = true;
        m_PreviewRenderDirty = true;
        m_HasValidPreviewFrame = false;
    }

    bool MaterialInstanceEditorPanel::Save(std::string* outError) {
        if (!m_Loaded || !m_FilePath || m_FilePath->empty()) {
            if (outError) *outError = "No file path assigned to MaterialInstance document.";
            return false;
        }
        std::string err;
        if (!MaterialInstanceCodec::Save(*m_FilePath, m_Document, &err)) {
            if (outError) *outError = err;
            m_Diagnostic = err;
            return false;
        }
        m_SavedDocument = m_Document;
        if (m_OnSavedCallback) {
            m_OnSavedCallback(*m_FilePath);
        }
        return true;
    }

    void MaterialInstanceEditorPanel::RefreshResolved() {
        MaterialGraphDiagnostic diag;
        std::string pathUtf8 = m_FilePath ? PathToUtf8(*m_FilePath) : std::string{};
        if (MaterialInstanceResolver::Resolve(m_Document, pathUtf8, m_LookupFn, m_Resolved, &diag)) {
            m_ResolvedValid = true;
            m_Diagnostic.clear();
            m_PinnedDependencies = m_Resolved.DependencyPaths;
        } else {
            m_ResolvedValid = false;
            m_Diagnostic = diag.Code.empty() ? diag.Message : (diag.Code + ": " + diag.Message);
            ReleasePinnedDependencies();
        }
        m_PreviewRenderDirty = true;
    }

    void MaterialInstanceEditorPanel::ReleasePinnedDependencies() {
        m_PinnedDependencies.clear();
    }

    uint64_t MaterialInstanceEditorPanel::AllocateNextLayerID(const std::vector<MaterialLayerStackEntry>& stack) const {
        uint64_t maxId = 0ull;
        for (const auto& entry : stack) {
            maxId = std::max(maxId, entry.LayerID);
        }
        for (const auto& entry : m_Resolved.EffectiveLayerStack) {
            maxId = std::max(maxId, entry.LayerID);
        }
        return maxId + 1ull;
    }

    void MaterialInstanceEditorPanel::EnsureEditableLayerStack(MaterialInstanceDocument& doc) const {
        if (doc.LayerStack.empty() && !m_Resolved.EffectiveLayerStack.empty()) {
            doc.LayerStack = m_Resolved.EffectiveLayerStack;
        }
    }

    void MaterialInstanceEditorPanel::PushUndoAndApply(std::string label, const MaterialInstanceDocument& nextDoc) {
        if (nextDoc == m_Document) return;
        m_UndoStack.push_back(UndoCommand{std::move(label), m_Document, nextDoc});
        m_RedoStack.clear();
        m_Document = nextDoc;
        RefreshResolved();
    }

    bool MaterialInstanceEditorPanel::SetScalarOverride(const std::string& paramName,
                                                        const MaterialValue& value,
                                                        std::string label) {
        if (!m_Loaded || paramName.empty()) return false;
        auto next = m_Document;
        next.ScalarOverrides[paramName] = value;
        PushUndoAndApply(std::move(label), next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearScalarOverride(const std::string& paramName) {
        if (!m_Loaded || !m_Document.ScalarOverrides.contains(paramName)) return false;
        auto next = m_Document;
        next.ScalarOverrides.erase(paramName);
        PushUndoAndApply("Reset Scalar Override: " + paramName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::SetTextureOverride(const std::string& slotName,
                                                         const std::string& texturePath) {
        if (!m_Loaded || slotName.empty()) return false;
        auto next = m_Document;
        next.TextureOverrides[slotName] = texturePath;
        PushUndoAndApply("Edit Texture Override: " + slotName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearTextureOverride(const std::string& slotName) {
        if (!m_Loaded || !m_Document.TextureOverrides.contains(slotName)) return false;
        auto next = m_Document;
        next.TextureOverrides.erase(slotName);
        PushUndoAndApply("Reset Texture Override: " + slotName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::SetStaticSwitchOverride(const std::string& switchName, bool value) {
        if (!m_Loaded || switchName.empty()) return false;
        auto next = m_Document;
        next.StaticSwitchOverrides[switchName] = value;
        PushUndoAndApply("Toggle StaticSwitch: " + switchName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearStaticSwitchOverride(const std::string& switchName) {
        if (!m_Loaded || !m_Document.StaticSwitchOverrides.contains(switchName)) return false;
        auto next = m_Document;
        next.StaticSwitchOverrides.erase(switchName);
        PushUndoAndApply("Reset StaticSwitch: " + switchName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ResetAllToParent() {
        if (!m_Loaded) return false;
        if (m_Document.ScalarOverrides.empty() &&
            m_Document.TextureOverrides.empty() &&
            m_Document.StaticSwitchOverrides.empty() &&
            !m_Document.SurfaceTypeOverride.has_value() &&
            !m_Document.CullModeOverride.has_value() &&
            !m_Document.DepthWriteOverride.has_value() &&
            m_Document.LayerStack.empty()) {
            return false;
        }
        auto next = m_Document;
        next.ScalarOverrides.clear();
        next.TextureOverrides.clear();
        next.StaticSwitchOverrides.clear();
        next.SurfaceTypeOverride.reset();
        next.CullModeOverride.reset();
        next.DepthWriteOverride.reset();
        next.LayerStack.clear();
        PushUndoAndApply("Reset All Overrides to Parent", next);
        return true;
    }

    uint64_t MaterialInstanceEditorPanel::AddLayer(const std::string& layerAssetPath,
                                                   const std::string& blendAssetPath,
                                                   const std::string& label) {
        if (!m_Loaded || layerAssetPath.empty()) return 0ull;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        const uint64_t newID = AllocateNextLayerID(next.LayerStack);
        MaterialLayerStackEntry entry{};
        entry.LayerID = newID;
        if (!label.empty()) {
            entry.Label = label;
        } else {
            entry.Label = PathToUtf8(PathFromUtf8(layerAssetPath).stem());
            if (entry.Label.empty()) entry.Label = "Layer";
        }
        entry.Enabled = true;
        entry.LayerAssetPath = layerAssetPath;
        if (!blendAssetPath.empty()) {
            entry.BlendAssetPath = blendAssetPath;
        } else if (!next.LayerStack.empty()) {
            entry.BlendAssetPath = "builtin://blends/MLB_WeightBlend";
        }
        next.LayerStack.push_back(std::move(entry));
        PushUndoAndApply("Add Material Layer", next);
        return newID;
    }

    bool MaterialInstanceEditorPanel::RemoveLayer(uint64_t layerID) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        const auto it = std::find_if(next.LayerStack.begin(), next.LayerStack.end(),
                                     [layerID](const auto& l) { return l.LayerID == layerID; });
        if (it == next.LayerStack.end()) return false;
        next.LayerStack.erase(it);
        PushUndoAndApply("Remove Material Layer", next);
        return true;
    }

    bool MaterialInstanceEditorPanel::MoveLayer(size_t fromIndex, size_t toIndex) {
        if (!m_Loaded) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        if (fromIndex >= next.LayerStack.size() || toIndex >= next.LayerStack.size() || fromIndex == toIndex) {
            return false;
        }
        auto item = std::move(next.LayerStack[fromIndex]);
        next.LayerStack.erase(next.LayerStack.begin() + static_cast<ptrdiff_t>(fromIndex));
        next.LayerStack.insert(next.LayerStack.begin() + static_cast<ptrdiff_t>(toIndex), std::move(item));
        if (!next.LayerStack.empty() && next.LayerStack.size() > 1u) {
            for (size_t i = 1u; i < next.LayerStack.size(); ++i) {
                if (next.LayerStack[i].BlendAssetPath.empty()) {
                    next.LayerStack[i].BlendAssetPath = "builtin://blends/MLB_WeightBlend";
                }
            }
        }
        PushUndoAndApply("Reorder Material Layer", next);
        return true;
    }

    uint64_t MaterialInstanceEditorPanel::DuplicateLayer(uint64_t layerID) {
        if (!m_Loaded || layerID == 0ull) return 0ull;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        const auto it = std::find_if(next.LayerStack.begin(), next.LayerStack.end(),
                                     [layerID](const auto& l) { return l.LayerID == layerID; });
        if (it == next.LayerStack.end()) return 0ull;
        MaterialLayerStackEntry copy = *it;
        const uint64_t newID = AllocateNextLayerID(next.LayerStack);
        copy.LayerID = newID;
        copy.Label = copy.Label.empty() ? ("Layer #" + std::to_string(newID)) : (copy.Label + " Copy");
        if (copy.BlendAssetPath.empty()) {
            copy.BlendAssetPath = "builtin://blends/MLB_WeightBlend";
        }
        next.LayerStack.insert(std::next(it), std::move(copy));
        PushUndoAndApply("Duplicate Material Layer", next);
        return newID;
    }

    bool MaterialInstanceEditorPanel::SetLayerEnabled(uint64_t layerID, bool enabled) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (l.Enabled == enabled) return false;
                l.Enabled = enabled;
                PushUndoAndApply("Toggle Material Layer", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerLabel(uint64_t layerID, const std::string& label) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (l.Label == label) return false;
                l.Label = label;
                PushUndoAndApply("Rename Material Layer", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerAsset(uint64_t layerID, const std::string& layerAssetPath) {
        if (!m_Loaded || layerID == 0ull || layerAssetPath.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.LayerAssetPath = layerAssetPath;
                PushUndoAndApply("Set Layer Asset", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerBlendAsset(uint64_t layerID, const std::string& blendAssetPath) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.BlendAssetPath = blendAssetPath;
                PushUndoAndApply("Set Layer Blend Asset", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerMaskTexture(uint64_t layerID,
                                                          const std::string& maskTexturePath,
                                                          const std::string& channel) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.MaskTexturePath = maskTexturePath;
                l.MaskChannel = channel.empty() ? std::string("R") : channel;
                PushUndoAndApply("Set Layer Mask Texture", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerScalarOverride(uint64_t layerID,
                                                             const std::string& paramName,
                                                             const MaterialValue& value,
                                                             std::string label) {
        if (!m_Loaded || layerID == 0ull || paramName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.LayerScalarOverrides[paramName] = value;
                PushUndoAndApply(std::move(label), next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::ClearLayerScalarOverride(uint64_t layerID, const std::string& paramName) {
        if (!m_Loaded || layerID == 0ull || paramName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (!l.LayerScalarOverrides.erase(paramName)) return false;
                PushUndoAndApply("Reset Layer Parameter: " + paramName, next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetLayerTextureOverride(uint64_t layerID,
                                                              const std::string& slotName,
                                                              const std::string& texturePath) {
        if (!m_Loaded || layerID == 0ull || slotName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.LayerTextureOverrides[slotName] = texturePath;
                PushUndoAndApply("Set Layer Texture: " + slotName, next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::ClearLayerTextureOverride(uint64_t layerID, const std::string& slotName) {
        if (!m_Loaded || layerID == 0ull || slotName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (!l.LayerTextureOverrides.erase(slotName)) return false;
                PushUndoAndApply("Reset Layer Texture: " + slotName, next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::SetBlendScalarOverride(uint64_t layerID,
                                                             const std::string& paramName,
                                                             const MaterialValue& value,
                                                             std::string label) {
        if (!m_Loaded || layerID == 0ull || paramName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                l.BlendScalarOverrides[paramName] = value;
                PushUndoAndApply(std::move(label), next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::ClearBlendScalarOverride(uint64_t layerID, const std::string& paramName) {
        if (!m_Loaded || layerID == 0ull || paramName.empty()) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (!l.BlendScalarOverrides.erase(paramName)) return false;
                PushUndoAndApply("Reset Blend Parameter: " + paramName, next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::ResetLayerOverrides(uint64_t layerID) {
        if (!m_Loaded || layerID == 0ull) return false;
        auto next = m_Document;
        EnsureEditableLayerStack(next);
        for (auto& l : next.LayerStack) {
            if (l.LayerID == layerID) {
                if (l.LayerScalarOverrides.empty() && l.LayerTextureOverrides.empty() &&
                    l.LayerStaticSwitchOverrides.empty() && l.BlendScalarOverrides.empty() &&
                    l.BlendTextureOverrides.empty() && l.MaskTexturePath.empty()) {
                    return false;
                }
                l.LayerScalarOverrides.clear();
                l.LayerTextureOverrides.clear();
                l.LayerStaticSwitchOverrides.clear();
                l.BlendScalarOverrides.clear();
                l.BlendTextureOverrides.clear();
                l.MaskTexturePath.clear();
                l.MaskChannel = "R";
                PushUndoAndApply("Reset Layer Overrides", next);
                return true;
            }
        }
        return false;
    }

    bool MaterialInstanceEditorPanel::Undo() {
        if (m_UndoStack.empty()) return false;
        UndoCommand cmd = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        m_Document = cmd.Before;
        m_RedoStack.push_back(std::move(cmd));
        RefreshResolved();
        return true;
    }

    bool MaterialInstanceEditorPanel::Redo() {
        if (m_RedoStack.empty()) return false;
        UndoCommand cmd = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        m_Document = cmd.After;
        m_UndoStack.push_back(std::move(cmd));
        RefreshResolved();
        return true;
    }

    void MaterialInstanceEditorPanel::SetPreviewMeshType(PreviewMeshType type) {
        if (m_PreviewMeshType != type) {
            const bool flat = (type == PreviewMeshType::Plane || type == PreviewMeshType::SubdividedPlane);
            m_PreviewMeshType = type;
            m_PreviewObjectYaw = flat ? 0.0f : 30.0f;
            m_PreviewObjectPitch = flat ? 0.0f : -15.0f;
            m_PreviewZoom = 1.0f;
            m_PreviewSceneDirty = true;
            m_PreviewRenderDirty = true;
        }
    }

    RHI::RHITexture* MaterialInstanceEditorPanel::GetPreviewColorTexture() const {
        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            return m_PreviewRHIViewport->GetColorTexture();
        }
        if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            return m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
        }
        return nullptr;
    }

    void MaterialInstanceEditorPanel::EnsurePreviewResources(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(64u, width);
        m_PreviewHeight = std::max(64u, height);
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) return;

        if (m_ImGuiLayer) {
            if (!m_PreviewRHIViewport) {
                InitRHI(m_ImGuiLayer);
            } else if (m_PreviewRHIViewport->GetWidth() != m_PreviewWidth ||
                       m_PreviewRHIViewport->GetHeight() != m_PreviewHeight) {
                m_PreviewRHIViewport->Resize(m_PreviewWidth, m_PreviewHeight);
            }
        } else {
            const SceneRenderSettings settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
                m_LookDevConfig, true, m_LookDevConfig.EnableTessellation, false, false, false, false, m_PreviewScene.get());
            ConfigureHeadlessInstancePreviewTargets(m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings);
        }
    }

    void MaterialInstanceEditorPanel::EnsurePreviewGeneration() {
        if (!m_ResolvedValid || !RHI::RHIDevice::Get().IsNativeReady()) {
            return;
        }
        auto& device = RHI::RHIDevice::Get();
        const RHI::RHIType backend = device.GetBackend();
        const uint64_t epoch = device.GetEpoch();
        const std::string desiredKey = m_Resolved.RootMasterPath + "|" + m_Resolved.PermutationKey;
        if (m_PreviewGeneration && m_PreviewGeneration->Native &&
            m_PreviewGenerationKey == desiredKey &&
            m_PreviewGenerationEpoch == epoch &&
            m_PreviewGenerationBackend == backend) {
            return;
        }

        const RHI::RHIShaderFormat fmt = (backend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        CompiledMaterialGraphProgram compiled{};
        MaterialGraphDiagnostic diag{};
        if (!MaterialGraphProgram::Compile(m_Resolved.EffectiveMasterGraph, fmt, compiled, &diag,
                                           MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
                                           MaterialGraphCompilerBackend::DXC, backend)) {
            m_PreviewDiagnostic = diag.Code + ": " + diag.Message;
            return;
        }

        MaterialGraphCompileResult res{};
        res.WorkingRevision = 1ull;
        res.DeviceEpoch = epoch;
        res.DocumentIdentity = m_Resolved.EffectiveMasterGraph.Identity;
        res.Target.Format = fmt;
        res.Target.Compiler = MaterialGraphCompilerBackend::DXC;
        res.Target.Backend = backend;
        res.Target.Native = true;
        res.Program = std::move(compiled);

        std::vector<std::string> liveSymbols;
        liveSymbols.reserve(res.Program.BindingPlan.Textures.size());
        for (const auto& t : res.Program.BindingPlan.Textures) {
            liveSymbols.push_back(t.ResourceName);
        }
        const std::span<const std::string> liveSpan(liveSymbols);
        if (!MaterialGraphResources::Resolve(m_Resolved.EffectiveMasterGraph, res.Program.Graph, res.Resources, &diag, &liveSpan)) {
            m_PreviewDiagnostic = diag.Code + ": " + diag.Message;
            return;
        }
        res.Success = true;

        std::shared_ptr<const MaterialGraphReadyGeneration> nextGen;
        bool finalized = false;
        auto finalizeFn = [&]() {
            finalized = MaterialGraphCompileQueue::FinalizeGeneration(
                m_Resolved.EffectiveMasterGraph, res, m_PreviewGeneration.get(), nextGen, &diag);
        };
        if (m_ImGuiLayer) {
            m_ImGuiLayer->ExecuteOnOwnerThread(finalizeFn);
        } else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(finalizeFn)) {
            finalizeFn();
        }
        if (!finalized || !nextGen || !nextGen->Native) {
            m_PreviewDiagnostic = diag.Code.empty() ? "Instance preview shader finalization failed" : (diag.Code + ": " + diag.Message);
            return;
        }
        m_PreviewGeneration = std::move(nextGen);
        m_PreviewGenerationKey = desiredKey;
        m_PreviewGenerationEpoch = epoch;
        m_PreviewGenerationBackend = backend;
        m_PreviewDiagnostic.clear();
    }

    void MaterialInstanceEditorPanel::RebuildPreviewScene() {
        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
        }
        m_PreviewLight = {};
        m_PreviewRimLight = {};
        m_PreviewSky = {};
        m_PreviewScene->Clear();

        m_PreviewEntity = m_PreviewScene->CreateEntity("InstancePreviewMesh");
        auto& mc = m_PreviewEntity.AddComponent<MeshInstance3D>();
        auto marshalMesh = [&](auto fn) {
            if (m_ImGuiLayer) m_ImGuiLayer->ExecuteOnOwnerThread(std::move(fn));
            else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(fn)) fn();
        };
        marshalMesh([&] {
            switch (m_PreviewMeshType) {
                case PreviewMeshType::Cube:
                    mc.AssetPath = "builtin://cube";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                    break;
                case PreviewMeshType::Cylinder:
                    mc.AssetPath = "builtin://cylinder";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCylinder();
                    break;
                case PreviewMeshType::Plane:
                    mc.AssetPath = "builtin://plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetPlane();
                    break;
                case PreviewMeshType::SubdividedPlane:
                    mc.AssetPath = "builtin://subdivided_plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSubdividedPlane();
                    break;
                case PreviewMeshType::Sphere:
                default:
                    mc.AssetPath = "builtin://sphere";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                    break;
            }
        });
        SyncPreviewMaterialComponent();
        SyncPreviewEnvironment();
        m_PreviewSceneDirty = false;
    }

    void MaterialInstanceEditorPanel::SyncPreviewMaterialComponent() {
        if (!m_PreviewScene || !m_PreviewEntity) return;
        if (!m_PreviewEntity.HasComponent<MaterialComponent>()) {
            m_PreviewEntity.AddComponent<MaterialComponent>();
        }
        auto& matComp = m_PreviewEntity.GetComponent<MaterialComponent>();
        if (m_ResolvedValid && m_PreviewGeneration && m_PreviewGeneration->Native) {
            const auto& master = m_Resolved.EffectiveMasterGraph;
            matComp.SetMaterialGraphAsset(UUID(master.Identity), "__studio_private_preview__");
            matComp.SurfaceType = (master.SurfaceType == "Transparent") ? SurfaceType::Transparent
                                : (master.SurfaceType == "Additive") ? SurfaceType::Additive
                                : (master.SurfaceType == "Cutout" || master.SurfaceType == "AlphaCutout") ? SurfaceType::Cutout
                                : SurfaceType::Opaque;
            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
            matComp.CullMode = (master.CullMode == "Front") ? CullMode::Front
                             : (master.CullMode == "None") ? CullMode::None : CullMode::Back;
            matComp.DepthWrite = master.DepthWrite;
            matComp.GraphInstance.Overrides.clear();
            for (const auto& [k, v] : m_Resolved.EffectiveScalarOverrides) {
                matComp.GraphInstance.Overrides.emplace(k, v);
            }
            matComp.GraphInstance.TextureOverrides.clear();
            for (const auto& [k, v] : m_Resolved.EffectiveTextureOverrides) {
                matComp.GraphInstance.TextureOverrides.emplace(k, v);
            }
            for (const auto& param : master.Parameters) {
                if (param.Name == "UVTiling" && param.Default.Type == MaterialValueType::Float2)
                    m_LookDevConfig.Mapping.Apply(matComp, m_PreviewMeshType);
            }
        } else {
            matComp.SetAsset(0, nullptr);
            matComp.AlbedoColor = glm::vec4(0.55f, 0.55f, 0.58f, 1.0f);
            matComp.Roughness = 0.5f;
            matComp.UseMaterialGraph = false;
            matComp.SyncToRHI();
        }
    }

    void MaterialInstanceEditorPanel::SyncPreviewEnvironment() {
        if (!m_PreviewScene) return;
        bool isTrans = false;
        if (m_PreviewEntity && m_PreviewEntity.HasComponent<MaterialComponent>()) {
            isTrans = MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(
                m_PreviewEntity.GetComponent<MaterialComponent>());
        }
        MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(
            *m_PreviewScene, m_LookDevConfig, isTrans, m_PreviewLight, m_PreviewRimLight, m_PreviewSky);
    }

    bool MaterialInstanceEditorPanel::RenderPreviewToTarget() {
        if (!m_Loaded || !m_ResolvedValid || !RHI::RHIDevice::Get().IsNativeReady() || !RenderService::Get().IsInitialized()) {
            return false;
        }
        EnsurePreviewGeneration();
        if (m_PreviewSceneDirty || !m_PreviewScene) {
            RebuildPreviewScene();
        } else {
            SyncPreviewMaterialComponent();
            SyncPreviewEnvironment();
        }
        if (!m_PreviewScene) return false;

        if (m_PreviewEntity && m_PreviewEntity.HasComponent<TransformComponent>()) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            glm::quat rot = glm::angleAxis(glm::radians(m_PreviewObjectPitch), glm::vec3(1.0f, 0.0f, 0.0f))
                          * glm::angleAxis(glm::radians(m_PreviewObjectYaw), glm::vec3(0.0f, 1.0f, 0.0f));
            if (m_PreviewMeshType == PreviewMeshType::Plane || m_PreviewMeshType == PreviewMeshType::SubdividedPlane) {
                rot *= glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            }
            const float baseScale = (m_PreviewMeshType == PreviewMeshType::Cube) ? (2.0f / 3.0f) : 1.0f;
            tc.Translation = glm::vec3(0.0f);
            tc.Rotation = glm::normalize(rot);
            tc.Scale = glm::vec3(baseScale / std::max(0.25f, m_PreviewZoom));
        }

        const MaterialComponent* matPtr = m_PreviewEntity.HasComponent<MaterialComponent>()
            ? &m_PreviewEntity.GetComponent<MaterialComponent>() : nullptr;
        const bool wantsTess = MaterialPreviewEnvironment::ResolveEffectiveTessellation(m_LookDevConfig, matPtr);
        const bool isTrans = matPtr ? MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(*matPtr) : false;
        const SceneRenderSettings settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            m_LookDevConfig, true, wantsTess, false, isTrans, false, false, m_PreviewScene.get());

        EnsurePreviewResources(m_PreviewWidth, m_PreviewHeight);

        const float aspect = (m_PreviewHeight > 0u) ? (float(m_PreviewWidth) / float(m_PreviewHeight)) : 1.0f;
        PerspectiveCamera camera(45.0f, std::max(0.01f, aspect), 0.05f, 24.0f);
        const glm::vec3 camPos(0.0f, 0.0f, 2.85f);
        camera.SetViewMatrix(glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), camPos);

        ViewRequest request{};
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_PreviewWidth;
        request.Height = m_PreviewHeight;
        request.Camera = camera;
        request.CameraCut = m_PreviewHistoryReset;
        request.DeltaTime = ImGui::GetCurrentContext() ? std::max(1e-4f, ImGui::GetIO().DeltaTime) : (1.0f / 60.0f);
        request.Settings = settings;
        ConfigurePreviewShadows(request, this, m_LookDevConfig.Mapping.Physical);
        request.Name = "MaterialInstancePreview";

        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            if (!m_PreviewRHIViewport->SetRenderOptions(settings, nullptr, nullptr, false)) {
                m_PreviewDiagnostic = "Instance preview target config failed";
                return false;
            }
            request.ColorTarget = m_PreviewRHIViewport->GetColorTexture();
            request.DepthTarget = m_PreviewRHIViewport->GetDepthTexture();
            request.ViewTargets = m_PreviewRHIViewport->GetTargets();
        } else if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            if (!ConfigureHeadlessInstancePreviewTargets(m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings)) {
                m_PreviewDiagnostic = "Instance headless preview target config failed";
                return false;
            }
            request.ColorTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
            request.DepthTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
            request.ViewTargets = m_HeadlessPreviewTargets;
        } else {
            m_PreviewDiagnostic = "Instance preview target unavailable";
            return false;
        }

        RenderWorld previewWorld;
        RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);
        m_LastPreviewResult = {};
        auto renderFn = [&]() {
            m_LastPreviewResult = RenderService::Get().RenderView(std::move(previewWorld), request, m_PreviewGeneration);
        };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderFn)) return false;
        } else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn)) {
            renderFn();
        }
        m_PreviewDiagnostic = m_LastPreviewResult.ErrorMessage;
        if (m_LastPreviewResult.Success) {
            m_PreviewHistoryReset = false;
            m_PreviewRenderDirty = false;
            m_HasValidPreviewFrame = true;
            m_LastPreviewDeviceEpoch = RHI::RHIDevice::Get().GetEpoch();
            m_LastPreviewToken = m_LastPreviewResult.CompletionToken;
            m_LastTelemetry = MaterialPreviewEnvironment::BuildTelemetrySummary(
                m_LookDevConfig, wantsTess, matPtr, m_LastPreviewResult.EffectiveRoute, false, 0u);
        }
        return m_LastPreviewResult.Success;
    }

    void MaterialInstanceEditorPanel::RenderPreviewPane(float paneWidth) {
        if (!ImGui::BeginChild("##MatInstPreviewPane", ImVec2(paneWidth, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        if (m_LookDevConfig.Mapping.Draw(m_PreviewMeshType)) m_PreviewRenderDirty = true;
        ImGui::SameLine();
        const char* meshNames[] = {"Sphere", "Cube", "Cylinder", "Plane", "Custom", "Subdiv Plane"};
        int meshIdx = static_cast<int>(m_PreviewMeshType);
        ImGui::SetNextItemWidth(92.0f);
        if (ImGui::Combo("##MatInstMesh", &meshIdx, meshNames, IM_ARRAYSIZE(meshNames))) {
            if (meshIdx != static_cast<int>(PreviewMeshType::Custom)) {
                SetPreviewMeshType(static_cast<PreviewMeshType>(meshIdx));
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(MaterialPreviewEnvironment::PresetLabel(m_LookDevConfig.Preset))) {
            m_LookDevConfig.Preset = MaterialPreviewEnvironment::NextPreset(m_LookDevConfig.Preset);
            m_PreviewHistoryReset = true;
            m_PreviewRenderDirty = true;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Tess##MatInstTess", &m_LookDevConfig.EnableTessellation)) {
            m_PreviewHistoryReset = true;
            m_PreviewRenderDirty = true;
        }
        ImGui::SameLine();
        ImGui::Checkbox("Auto##MatInstAuto", &m_PreviewTurntable);

        if (m_PreviewTurntable && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            m_PreviewObjectYaw += ImGui::GetIO().DeltaTime * 28.0f;
            if (m_PreviewObjectYaw > 360.0f) m_PreviewObjectYaw -= 360.0f;
            m_PreviewRenderDirty = true;
        }

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float vpW = std::max(96.0f, avail.x);
        const float vpH = std::max(120.0f, std::min(vpW, avail.y - 42.0f));
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + vpW, p0.y + vpH);

        const uint32_t nextW = static_cast<uint32_t>(vpW);
        const uint32_t nextH = static_cast<uint32_t>(vpH);
        const bool sizeChanged = !m_PreviewRHIViewport ||
                                 m_PreviewRHIViewport->GetWidth() != nextW ||
                                 m_PreviewRHIViewport->GetHeight() != nextH ||
                                 m_PreviewRHIViewport->GetImTextureID() == 0;
        const bool deviceChanged = RHI::RHIDevice::Get().IsNativeReady() &&
                                   (RHI::RHIDevice::Get().GetEpoch() != m_LastPreviewDeviceEpoch);
        m_PreviewWidth = nextW;
        m_PreviewHeight = nextH;
        const bool needsRender =
            m_PreviewRenderDirty ||
            !m_HasValidPreviewFrame ||
            m_PreviewSceneDirty ||
            m_PreviewHistoryReset ||
            sizeChanged ||
            deviceChanged ||
            (m_LookDevConfig.Preset == MaterialPreviewPreset::MatchScene);
        const bool rendered = needsRender ? RenderPreviewToTarget() : m_HasValidPreviewFrame;

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255));
        if (rendered && m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid() &&
            m_PreviewRHIViewport->GetImTextureID() != 0) {
            const glm::vec2 uv0 = m_PreviewRHIViewport->GetUV0();
            const glm::vec2 uv1 = m_PreviewRHIViewport->GetUV1();
            drawList->AddImage(
                static_cast<ImTextureID>(m_PreviewRHIViewport->GetImTextureID()),
                p0, p1, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
        } else {
            const char* msg = m_PreviewDiagnostic.empty() ? "3D Look-Dev Preview" : m_PreviewDiagnostic.c_str();
            drawList->AddText(ImVec2(p0.x + 8.0f, p0.y + vpH * 0.5f - 8.0f), IM_COL32(190, 196, 208, 255), msg);
        }

        ImGui::SetCursorScreenPos(p0);
        ImGui::InvisibleButton("##MatInstPreviewHit", ImVec2(vpW, vpH));
        if (ImGui::IsItemHovered()) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) {
                m_PreviewZoom = std::clamp(m_PreviewZoom - wheel * 0.12f, 0.35f, 3.0f);
                m_PreviewRenderDirty = true;
            }
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            const ImVec2 d = ImGui::GetIO().MouseDelta;
            if (d.x != 0.0f || d.y != 0.0f) {
                if (ImGui::GetIO().KeyCtrl || ImGui::IsKeyDown(ImGuiKey_L)) {
                    m_LookDevConfig.KeyAzimuthDeg += d.x * 0.75f;
                    m_LookDevConfig.KeyElevationDeg = std::clamp(m_LookDevConfig.KeyElevationDeg - d.y * 0.55f, 5.0f, 85.0f);
                } else {
                    m_PreviewObjectYaw += d.x * 0.75f;
                    m_PreviewObjectPitch = std::clamp(m_PreviewObjectPitch + d.y * 0.75f, -85.0f, 85.0f);
                }
                m_PreviewRenderDirty = true;
            }
        }

        if (!m_LastTelemetry.RouteLabel.empty()) {
            ImGui::TextDisabled("%s | %s", m_LastTelemetry.RouteLabel.c_str(), m_LastTelemetry.ReliefLabel.c_str());
        }
        ImGui::EndChild();
    }

    void MaterialInstanceEditorPanel::OnImGuiRender(bool* pOpen) {
        if (pOpen && !*pOpen) return;
        std::string title = "Material Instance Editor";
        if (m_Loaded) {
            title += " - " + (m_Document.Name.empty() ? std::string("Untitled") : m_Document.Name);
            if (IsDirty()) title += "*";
        }
        title += "###MaterialInstanceEditorPanel";

        ImGui::SetNextWindowSize(ImVec2(820.0f, 640.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), pOpen)) {
            ImGui::End();
            return;
        }

        if (!m_Loaded) {
            ImGui::TextDisabled("No Material Instance asset loaded.");
            if (!m_Diagnostic.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", m_Diagnostic.c_str());
            }
            ImGui::End();
            return;
        }

        // Toolbar
        if (ImGui::Button("Save", ImVec2(64.0f, 24.0f))) {
            std::string err;
            Save(&err);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!CanUndo());
        if (ImGui::Button("Undo", ImVec2(56.0f, 24.0f))) Undo();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!CanRedo());
        if (ImGui::Button("Redo", ImVec2(56.0f, 24.0f))) Redo();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reset All", ImVec2(84.0f, 24.0f))) {
            ResetAllToParent();
        }
        ImGui::SameLine();
        if (ImGui::Button(m_ShowPreviewPane ? "Hide Preview" : "Show Preview", ImVec2(102.0f, 24.0f))) {
            m_ShowPreviewPane = !m_ShowPreviewPane;
        }
        if (m_ResolvedValid && !m_Resolved.RootMasterPath.empty() && m_OnOpenMasterCallback) {
            ImGui::SameLine();
            if (ImGui::Button("Open Master", ImVec2(98.0f, 24.0f))) {
                m_OnOpenMasterCallback(FileSystem::ResolveAssetPath(PathFromUtf8(m_Resolved.RootMasterPath)));
            }
        }

        ImGui::Separator();

        if (!m_Diagnostic.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", m_Diagnostic.c_str());
            ImGui::Separator();
        }

        // Clickable Parent Hierarchy Breadcrumb
        if (m_ResolvedValid && !m_Resolved.ParentChainPaths.empty()) {
            ImGui::TextDisabled("Parent Chain:");
            for (size_t idx = m_Resolved.ParentChainPaths.size(); idx > 0; --idx) {
                const auto& p = m_Resolved.ParentChainPaths[idx - 1u];
                const std::string shortName = PathToUtf8(PathFromUtf8(p).filename());
                ImGui::SameLine();
                ImGui::PushID(static_cast<int>(idx));
                if (ImGui::SmallButton(shortName.c_str())) {
                    const std::filesystem::path resolvedParent = FileSystem::ResolveAssetPath(PathFromUtf8(p));
                    const std::filesystem::path target = resolvedParent.empty() ? PathFromUtf8(p) : resolvedParent;
                    if (p == m_Resolved.RootMasterPath && m_OnOpenMasterCallback) {
                        m_OnOpenMasterCallback(target);
                    } else if (m_OnOpenParentCallback) {
                        m_OnOpenParentCallback(target);
                    } else if (std::filesystem::exists(target)) {
                        OpenFile(target);
                    }
                }
                ImGui::PopID();
                if (idx > 1u) {
                    ImGui::SameLine();
                    ImGui::TextDisabled(">");
                }
            }
            if (!m_Resolved.PermutationKey.empty()) {
                ImGui::TextDisabled("Permutation: %s", m_Resolved.PermutationKey.c_str());
            }
            ImGui::Separator();
        }

        if (!m_ResolvedValid) {
            ImGui::TextWrapped("Fix the parent chain above to inspect and override master parameters.");
            ImGui::End();
            return;
        }

        if (m_ShowPreviewPane) {
            const float previewW = std::clamp(ImGui::GetContentRegionAvail().x * 0.36f, 220.0f, 340.0f);
            RenderPreviewPane(previewW);
            ImGui::SameLine();
        }

        if (!ImGui::BeginChild("##MatInstParamsPane", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
            ImGui::EndChild();
            ImGui::End();
            return;
        }

        auto drawResetButton = [](bool isOverridden) -> bool {
            if (isOverridden) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.78f, 0.24f, 1.0f));
            }
            ImGui::BeginDisabled(!isOverridden);
            const bool clicked = ImGui::Button("<-", ImVec2(34.0f, 0.0f));
            ImGui::EndDisabled();
            if (isOverridden) {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && isOverridden) {
                ImGui::SetTooltip("Reset to parent value");
            }
            return clicked;
        };

        auto drawScalarOverrideRow = [&](const MaterialGraphParameter& param, const ReliefScalarSpec* reliefSpec) {
            ImGui::PushID(param.Name.c_str());
            const bool isOverridden = m_Document.ScalarOverrides.contains(param.Name);
            bool checked = isOverridden;
            if (ImGui::Checkbox("##OverrideScalar", &checked)) {
                if (checked) {
                    auto effIt = m_Resolved.EffectiveScalarOverrides.find(param.Name);
                    MaterialValue initVal = (effIt != m_Resolved.EffectiveScalarOverrides.end()) ? effIt->second : param.Default;
                    SetScalarOverride(param.Name, initVal, "Enable Override: " + param.Name);
                } else {
                    ClearScalarOverride(param.Name);
                }
            }
            ImGui::SameLine();
            ImGui::Text("%s", param.Name.c_str());
            ImGui::SameLine(185.0f);

            auto effIt = m_Resolved.EffectiveScalarOverrides.find(param.Name);
            MaterialValue cur = (effIt != m_Resolved.EffectiveScalarOverrides.end()) ? effIt->second : param.Default;
            const size_t width = static_cast<size_t>(param.Default.Type) + 1u;
            cur.Components.resize(width, 0.0f);
            cur.Type = param.Default.Type;

            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 42.0f));
            bool edited = false;
            if (param.Default.Type == MaterialValueType::Float) {
                if (reliefSpec) {
                    if (reliefSpec->IsInteger) {
                        int iv = std::clamp(static_cast<int>(std::lround(cur.Components[0])),
                                            static_cast<int>(reliefSpec->MinValue),
                                            static_cast<int>(reliefSpec->MaxValue));
                        edited = ImGui::SliderInt("##Val", &iv,
                                                  static_cast<int>(reliefSpec->MinValue),
                                                  static_cast<int>(reliefSpec->MaxValue));
                        if (edited) cur.Components[0] = static_cast<float>(iv);
                    } else {
                        float fv = std::clamp(cur.Components[0], reliefSpec->MinValue, reliefSpec->MaxValue);
                        edited = ImGui::SliderFloat("##Val", &fv, reliefSpec->MinValue, reliefSpec->MaxValue, reliefSpec->Format);
                        if (edited) cur.Components[0] = std::clamp(fv, reliefSpec->MinValue, reliefSpec->MaxValue);
                    }
                } else {
                    edited = ImGui::DragFloat("##Val", &cur.Components[0], 0.01f);
                }
            } else if (param.Default.Type == MaterialValueType::Float2) {
                edited = ImGui::DragFloat2("##Val", cur.Components.data(), 0.01f);
            } else if (param.Default.Type == MaterialValueType::Float3) {
                edited = ImGui::ColorEdit3("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            } else {
                edited = ImGui::ColorEdit4("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            }
            if (edited) {
                SetScalarOverride(param.Name, cur);
            }
            ImGui::SameLine();
            if (drawResetButton(isOverridden)) {
                ClearScalarOverride(param.Name);
            }
            ImGui::PopID();
        };

        auto drawTextureOverrideRow = [&](const std::string& slotName, const std::string& defaultPath) {
            ImGui::PushID(slotName.c_str());
            const bool isOverridden = m_Document.TextureOverrides.contains(slotName);
            bool checked = isOverridden;
            auto effIt = m_Resolved.EffectiveTextureOverrides.find(slotName);
            std::string activePath = (effIt != m_Resolved.EffectiveTextureOverrides.end()) ? effIt->second : defaultPath;

            if (ImGui::Checkbox("##OverrideTex", &checked)) {
                if (checked) {
                    SetTextureOverride(slotName, activePath);
                } else {
                    ClearTextureOverride(slotName);
                }
            }
            ImGui::SameLine();
            ImGui::Text("%s", slotName.c_str());
            ImGui::SameLine(185.0f);

            char buf[512]{};
            const size_t copyLen = std::min(activePath.size(), sizeof(buf) - 1);
            std::memcpy(buf, activePath.data(), copyLen);
            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 42.0f));
            if (ImGui::InputText("##TexPath", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                SetTextureOverride(slotName, std::string(buf));
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* dropped = static_cast<const char*>(payload->Data);
                    if (dropped && dropped[0] != '\0') {
                        std::error_code ec;
                        std::filesystem::path droppedPath = PathFromUtf8(dropped);
                        std::filesystem::path rel = std::filesystem::relative(droppedPath, FileSystem::GetAssetDirectory(), ec);
                        const std::string stored = (!ec && !rel.empty() && !PathToUtf8(rel).starts_with(".."))
                            ? PathToUtf8(rel.lexically_normal()) : std::string(dropped);
                        SetTextureOverride(slotName, stored);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::SameLine();
            if (drawResetButton(isOverridden)) {
                ClearTextureOverride(slotName);
            }
            ImGui::PopID();
        };

        struct TexSlotEntry {
            std::string SlotName;
            std::string DefaultPath;
            InstanceParamGroup Group;
        };
        std::vector<TexSlotEntry> texSlots;
        std::vector<std::string> mpcRefs;
        for (const auto& node : m_Resolved.EffectiveMasterGraph.Nodes) {
            if (node.Type == "TextureParameter2D" || node.Type == "SampleTexture2DLOD" ||
                node.Type == "TriplanarSample" || node.Type == "ParallaxOcclusionMapping") {
                std::string slotName;
                std::string defaultPath;
                for (const auto& prop : node.Properties) {
                    if (prop.Name == "parameterName") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) slotName = *s;
                    } else if (prop.Name == "texturePath") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) defaultPath = *s;
                    }
                }
                if (!slotName.empty()) {
                    texSlots.push_back({slotName, defaultPath, ClassifyParamGroup(slotName)});
                }
            } else if (node.Type == "CollectionParameter") {
                std::string collPath;
                std::string paramName;
                for (const auto& prop : node.Properties) {
                    if (prop.Name == "collectionPath") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) collPath = *s;
                    } else if (prop.Name == "parameterName") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) paramName = *s;
                    }
                }
                if (!paramName.empty()) {
                    mpcRefs.push_back(collPath.empty() ? paramName : (collPath + " :: " + paramName));
                }
            }
        }

        struct GroupDef { InstanceParamGroup Group; const char* Label; };
        constexpr std::array<GroupDef, 6> kGroups{{
            {InstanceParamGroup::Albedo,    "Albedo"},
            {InstanceParamGroup::Normal,    "Normal"},
            {InstanceParamGroup::Surface,   "Surface"},
            {InstanceParamGroup::Relief,    "Relief & Displacement"},
            {InstanceParamGroup::GlobalMPC, "Global / MPC"},
            {InstanceParamGroup::Advanced,  "Advanced"}
        }};

        if (ImGui::BeginTabBar("##MatInstEditorTabs")) {
            if (ImGui::BeginTabItem("Details")) {
                for (const auto& gdef : kGroups) {
                    std::vector<const MaterialGraphParameter*> groupScalars;
                    for (const auto& p : m_Resolved.EffectiveMasterGraph.Parameters) {
                        bool isBlend = false;
                        uint64_t lid = 0ull;
                        std::string_view localName;
                        if (m_Resolved.HasLayerStack && ParseScopedLayerParam(p.Name, isBlend, lid, localName)) {
                            continue;
                        }
                        if (ClassifyParamGroup(p.Name) == gdef.Group) {
                            groupScalars.push_back(&p);
                        }
                    }
                    std::vector<const TexSlotEntry*> groupTexs;
                    for (const auto& t : texSlots) {
                        bool isBlend = false;
                        uint64_t lid = 0ull;
                        std::string_view localName;
                        if (m_Resolved.HasLayerStack && ParseScopedLayerParam(t.SlotName, isBlend, lid, localName)) {
                            continue;
                        }
                        if (t.Group == gdef.Group) {
                            groupTexs.push_back(&t);
                        }
                    }
                    const bool hasMpcList = (gdef.Group == InstanceParamGroup::GlobalMPC && !mpcRefs.empty());
                    if (groupScalars.empty() && groupTexs.empty() && !hasMpcList) {
                        continue;
                    }
                    if (ImGui::CollapsingHeader(gdef.Label, ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::PushID(gdef.Label);
                        for (const auto* p : groupScalars) {
                            drawScalarOverrideRow(*p, FindReliefScalarSpec(p->Name));
                        }
                        for (const auto* t : groupTexs) {
                            drawTextureOverrideRow(t->SlotName, t->DefaultPath);
                        }
                        if (hasMpcList) {
                            ImGui::TextDisabled("Referenced Collection Parameters:");
                            for (const auto& r : mpcRefs) {
                                ImGui::BulletText("%s", r.c_str());
                            }
                        }
                        ImGui::PopID();
                    }
                }

                // StaticSwitch Overrides
                if (ImGui::CollapsingHeader("Static Switches", ImGuiTreeNodeFlags_DefaultOpen)) {
                    int switchCount = 0;
                    for (const auto& node : m_Resolved.EffectiveMasterGraph.Nodes) {
                        if (node.Type != "StaticSwitch") continue;
                        std::string swName;
                        bool effVal = false;
                        for (const auto& prop : node.Properties) {
                            if (prop.Name == "name") {
                                if (const auto* s = std::get_if<std::string>(&prop.Value)) swName = *s;
                            } else if (prop.Name == "defaultValue") {
                                if (const auto* b = std::get_if<bool>(&prop.Value)) effVal = *b;
                            }
                        }
                        if (swName.empty()) continue;
                        ++switchCount;

                        ImGui::PushID(swName.c_str());
                        const bool isOverridden = m_Document.StaticSwitchOverrides.contains(swName);
                        bool checked = isOverridden;
                        if (ImGui::Checkbox("##OverrideSW", &checked)) {
                            if (checked) {
                                SetStaticSwitchOverride(swName, effVal);
                            } else {
                                ClearStaticSwitchOverride(swName);
                            }
                        }
                        ImGui::SameLine();
                        bool swState = effVal;
                        if (ImGui::Checkbox(swName.c_str(), &swState)) {
                            SetStaticSwitchOverride(swName, swState);
                        }
                        ImGui::SameLine(std::max(120.0f, ImGui::GetContentRegionAvail().x - 42.0f));
                        if (drawResetButton(isOverridden)) {
                            ClearStaticSwitchOverride(swName);
                        }
                        ImGui::PopID();
                    }
                    if (switchCount == 0) {
                        ImGui::TextDisabled("Master MaterialGraph declares no StaticSwitch nodes.");
                    }
                }
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Layer Parameters")) {
                ImGui::TextDisabled("Add Layer:");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Soil")) AddLayer("builtin://layers/ML_Soil", "builtin://blends/MLB_WeightBlend", "Soil");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Grass")) AddLayer("builtin://layers/ML_Grass", "builtin://blends/MLB_HeightLerpRNM", "Grass");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Wetness")) AddLayer("builtin://layers/ML_Wetness", "builtin://blends/MLB_WeightBlend", "Wetness");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ PBR")) AddLayer("builtin://layers/ML_SimplePBR", "builtin://blends/MLB_WeightBlend", "PBR");
                if (m_Resolved.SingleLayerFastPath) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.46f, 0.86f, 0.56f, 1.0f), "[Single-Layer Fast Path]");
                }
                ImGui::Separator();

                const auto& stack = m_Document.LayerStack.empty() ? m_Resolved.EffectiveLayerStack : m_Document.LayerStack;
                if (stack.empty()) {
                    ImGui::TextDisabled("No Material Layers assigned. Add a layer above to author layered materials.");
                } else {
                    for (size_t idx = 0; idx < stack.size(); ++idx) {
                        const MaterialLayerStackEntry layerCopy = stack[idx];
                        const uint64_t lid = layerCopy.LayerID;
                        ImGui::PushID(static_cast<int>(lid));
                        ImGui::SeparatorText(layerCopy.Label.empty() ? "Layer" : layerCopy.Label.c_str());

                        // Drag-and-drop source and target for layer reordering
                        if (ImGui::SmallButton("::")) {
                            // Drag handle button
                        }
                        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                            ImGui::SetDragDropPayload("MAT_INST_LAYER_IDX", &idx, sizeof(idx));
                            ImGui::Text("Move Layer #%llu (%s)", static_cast<unsigned long long>(lid), layerCopy.Label.c_str());
                            ImGui::EndDragDropSource();
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("MAT_INST_LAYER_IDX")) {
                                const size_t srcIdx = *static_cast<const size_t*>(payload->Data);
                                MoveLayer(srcIdx, idx);
                            }
                            ImGui::EndDragDropTarget();
                        }
                        ImGui::SameLine();
                        bool enabled = layerCopy.Enabled;
                        if (ImGui::Checkbox("##Enabled", &enabled)) {
                            SetLayerEnabled(lid, enabled);
                        }
                        ImGui::SameLine();
                        ImGui::TextDisabled("ID#%llu", static_cast<unsigned long long>(lid));
                        ImGui::SameLine();
                        ImGui::BeginDisabled(idx == 0);
                        if (ImGui::SmallButton("Up")) MoveLayer(idx, idx - 1u);
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        ImGui::BeginDisabled(idx + 1u >= stack.size());
                        if (ImGui::SmallButton("Dn")) MoveLayer(idx, idx + 1u);
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Dup")) DuplicateLayer(lid);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Reset")) ResetLayerOverrides(lid);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Remove")) {
                            RemoveLayer(lid);
                            ImGui::PopID();
                            break;
                        }

                        char layerAssetBuf[256]{};
                        std::memcpy(layerAssetBuf, layerCopy.LayerAssetPath.data(),
                                    std::min(layerCopy.LayerAssetPath.size(), sizeof(layerAssetBuf) - 1));
                        ImGui::SetNextItemWidth(240.0f);
                        if (ImGui::InputText("Layer Asset", layerAssetBuf, sizeof(layerAssetBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                            SetLayerAsset(lid, std::string(layerAssetBuf));
                        }
                        if (idx > 0) {
                            char blendAssetBuf[256]{};
                            std::memcpy(blendAssetBuf, layerCopy.BlendAssetPath.data(),
                                        std::min(layerCopy.BlendAssetPath.size(), sizeof(blendAssetBuf) - 1));
                            ImGui::SetNextItemWidth(240.0f);
                            if (ImGui::InputText("Blend Asset", blendAssetBuf, sizeof(blendAssetBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                                SetLayerBlendAsset(lid, std::string(blendAssetBuf));
                            }
                            char maskBuf[256]{};
                            std::memcpy(maskBuf, layerCopy.MaskTexturePath.data(),
                                        std::min(layerCopy.MaskTexturePath.size(), sizeof(maskBuf) - 1));
                            ImGui::SetNextItemWidth(190.0f);
                            if (ImGui::InputText("##MaskPath", maskBuf, sizeof(maskBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                                SetLayerMaskTexture(lid, std::string(maskBuf), layerCopy.MaskChannel);
                            }
                            ImGui::SameLine();
                            const char* chNames[] = { "R", "G", "B", "A" };
                            int chIdx = (layerCopy.MaskChannel == "G") ? 1 : (layerCopy.MaskChannel == "B") ? 2 : (layerCopy.MaskChannel == "A") ? 3 : 0;
                            ImGui::SetNextItemWidth(46.0f);
                            if (ImGui::Combo("Mask", &chIdx, chNames, 4)) {
                                SetLayerMaskTexture(lid, layerCopy.MaskTexturePath, chNames[chIdx]);
                            }
                        }

                        // Layer & Blend parameter overrides scoped to this LayerID
                        for (const auto& p : m_Resolved.EffectiveMasterGraph.Parameters) {
                            bool isBlend = false;
                            uint64_t paramLid = 0ull;
                            std::string_view localName;
                            if (!ParseScopedLayerParam(p.Name, isBlend, paramLid, localName) || paramLid != lid) {
                                continue;
                            }
                            const std::string localStr(localName);
                            const auto& ovMap = isBlend ? layerCopy.BlendScalarOverrides : layerCopy.LayerScalarOverrides;
                            const bool isOverridden = ovMap.contains(localStr);
                            auto effIt = m_Resolved.EffectiveScalarOverrides.find(p.Name);
                            MaterialValue cur = (effIt != m_Resolved.EffectiveScalarOverrides.end()) ? effIt->second : p.Default;
                            const size_t w = static_cast<size_t>(p.Default.Type) + 1u;
                            cur.Components.resize(w, 0.0f);
                            cur.Type = p.Default.Type;

                            ImGui::PushID(p.Name.c_str());
                            bool ovChecked = isOverridden;
                            if (ImGui::Checkbox("##Ov", &ovChecked)) {
                                if (ovChecked) {
                                    if (isBlend) SetBlendScalarOverride(lid, localStr, cur);
                                    else SetLayerScalarOverride(lid, localStr, cur);
                                } else {
                                    if (isBlend) ClearBlendScalarOverride(lid, localStr);
                                    else ClearLayerScalarOverride(lid, localStr);
                                }
                            }
                            ImGui::SameLine();
                            ImGui::Text("%s%s", isBlend ? "[Blend] " : "", localStr.c_str());
                            ImGui::SameLine(185.0f);
                            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 42.0f));
                            bool edited = false;
                            if (p.Default.Type == MaterialValueType::Float3) {
                                edited = ImGui::ColorEdit3("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                            } else if (p.Default.Type == MaterialValueType::Float4) {
                                edited = ImGui::ColorEdit4("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                            } else if (p.Default.Type == MaterialValueType::Float2) {
                                edited = ImGui::DragFloat2("##Val", cur.Components.data(), 0.01f);
                            } else {
                                edited = ImGui::DragFloat("##Val", &cur.Components[0], 0.01f);
                            }
                            if (edited) {
                                if (isBlend) SetBlendScalarOverride(lid, localStr, cur);
                                else SetLayerScalarOverride(lid, localStr, cur);
                            }
                            ImGui::SameLine();
                            if (drawResetButton(isOverridden)) {
                                if (isBlend) ClearBlendScalarOverride(lid, localStr);
                                else ClearLayerScalarOverride(lid, localStr);
                            }
                            ImGui::PopID();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::EndChild();
        ImGui::End();
    }

} // namespace Kite
