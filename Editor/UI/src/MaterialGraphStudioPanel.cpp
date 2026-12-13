#include "MaterialGraphStudioInternal.hpp"

namespace Kite {
namespace MaterialGraphStudioInternal {
    const char* ValueTypeLabel(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return "Float";
            case MaterialValueType::Float2: return "Float2";
            case MaterialValueType::Float3: return "Float3";
            case MaterialValueType::Float4: return "Float4";
            case MaterialValueType::MaterialAttributes: return "MaterialAttributes";
        }
        return "Float";
    }

    MaterialValueType ValueTypeFromIndex(int idx) {
        switch (idx) {
            case 1: return MaterialValueType::Float2;
            case 2: return MaterialValueType::Float3;
            case 3: return MaterialValueType::Float4;
            default: return MaterialValueType::Float;
        }
    }

    int IndexFromValueType(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 0;
            case MaterialValueType::Float2: return 1;
            case MaterialValueType::Float3: return 2;
            case MaterialValueType::Float4: return 3;
            case MaterialValueType::MaterialAttributes: return 4;
        }
        return 0;
    }

    size_t ValueWidth(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 1;
            case MaterialValueType::Float2: return 2;
            case MaterialValueType::Float3: return 3;
            case MaterialValueType::Float4: return 4;
            case MaterialValueType::MaterialAttributes: return 0;
        }
        return 1;
    }

    std::string FormatDefaultSummary(const MaterialValue& val) {
        char buf[96]{};
        if (val.Components.empty()) return {};
        if (val.Components.size() == 1) {
            std::snprintf(buf, sizeof(buf), "%.2f", val.Components[0]);
        } else if (val.Components.size() == 2) {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f)", val.Components[0], val.Components[1]);
        } else if (val.Components.size() == 3) {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f)",
                          val.Components[0], val.Components[1], val.Components[2]);
        } else {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f, %.2f)",
                          val.Components[0], val.Components[1], val.Components[2], val.Components[3]);
        }
        return std::string(buf);
    }

    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
        if (needle.empty()) return true;
        auto it = std::search(
            haystack.begin(), haystack.end(),
            needle.begin(), needle.end(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            });
        return it != haystack.end();
    }

    ImU32 HeaderColorForNode(const MaterialGraphNode& node, const MaterialNodeRegistry& registry) {
        const auto* def = registry.Find(node.Type);
        if (def && def->Role == MaterialNodeRole::SurfaceOutput) return IM_COL32(108, 54, 48, 255);
        if (node.Type == "ParameterRef" || node.Type == "Constant" || node.Type == "InputUV") {
            return IM_COL32(46, 92, 84, 255);
        }
        if (node.Type == "SampleTexture2D") return IM_COL32(96, 76, 44, 255);
        if (node.Type == "BlendNormal" || node.Type == "UnpackNormal" || node.Type == "Fresnel") {
            return IM_COL32(72, 66, 114, 255);
        }
        if (node.Type == "ParticleColor" || node.Type == "ParticleAge" || node.Type == "ParticleVelocity" ||
            node.Type == "ParticleRandom" || node.Type == "ParticleCustomData" || node.Type == "FlipbookUV" ||
            node.Type == "SoftParticleFade" || node.Type == "CameraDistanceFade") {
            return IM_COL32(110, 68, 38, 255);
        }
        return IM_COL32(46, 78, 116, 255);
    }

    void CopyBufferSafe(char* dst, size_t dstSize, std::string_view src) {
        if (dstSize == 0) return;
        const size_t n = std::min(dstSize - 1, src.size());
        std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }

    const char* TargetFormatLabel(RHI::RHIShaderFormat format) {
        switch (format) {
            case RHI::RHIShaderFormat::SPIRV: return "SPIR-V";
            case RHI::RHIShaderFormat::DXBC: return "DXBC";
            default: return "DXIL";
        }
    }
} // namespace MaterialGraphStudioInternal

using namespace Kite::MaterialGraphStudioInternal;

    MaterialGraphStudioPanel::MaterialGraphStudioPanel()
        : MaterialGraphStudioPanel(MaterialNodeRegistry::Builtins()) {
    }

    MaterialGraphStudioPanel::MaterialGraphStudioPanel(MaterialNodeRegistry registry)
        : m_Session(std::move(registry)) {
        m_Target = EffectiveTarget();
        RebuildCatalog();
        RefreshValidationIfNeeded();
    }

    MaterialGraphStudioPanel::~MaterialGraphStudioPanel() {
        Shutdown();
    }

    void MaterialGraphStudioPanel::InitRHI(ImGuiLayer* imguiLayer) {
        m_ImGuiLayer = imguiLayer;
        m_DeferredRelease = imguiLayer ? imguiLayer->GetDeferredReleaser() : GuiDeferredReleaser{};
        if (m_ImGuiLayer && RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_PreviewRHIViewport) {
                m_PreviewRHIViewport = std::make_unique<RHIViewportDescriptor>();
            }
            RHIViewportDesc desc;
            desc.Width = std::max(1u, m_PreviewWidth);
            desc.Height = std::max(1u, m_PreviewHeight);
            desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            desc.EnableDepth = true;
            desc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            desc.DebugName = "MaterialGraphStudioPreviewViewport";
            m_PreviewRHIViewport->Init(m_ImGuiLayer, desc);
        }
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::SetSceneContext(Scene* scene, const SceneSerializerContext* serializerContext) {
        m_Scene = scene;
        m_SerializerContext = serializerContext;
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::SetSceneRenderSettings(const SceneRenderSettings& settings) {
        m_SceneRenderSettings = settings;
        m_HasSceneRenderSettings = true;
    }

    void MaterialGraphStudioPanel::SetMatchSceneRenderPolicy(bool enabled) {
        if (m_MatchSceneRenderPolicy == enabled) return;
        m_MatchSceneRenderPolicy = enabled;
        m_PreviewHistoryReset = true;
    }

    namespace {
        bool ExecuteOnRHIOwnerThread(const ImGuiLayer* imguiLayer, std::function<void()> task) {
            if (!task) return true;
            auto& device = RHI::RHIDevice::Get();
            if (!device.IsNativeReady() || device.IsOwnerThread()) {
                task();
                return true;
            }
            bool ranOnOwnerThread = false;
            auto wrapped = [&]() {
                if (!RHI::RHIDevice::Get().IsNativeReady() || RHI::RHIDevice::Get().IsOwnerThread()) {
                    task();
                    ranOnOwnerThread = true;
                }
            };
            const bool dispatched = imguiLayer
                ? imguiLayer->ExecuteOnOwnerThread(wrapped)
                : ImGuiLayer::ExecuteOnActiveOwnerThread(wrapped);
            return dispatched && ranOnOwnerThread;
        }

        bool FinalizeCompiledGeneration(const ImGuiLayer* imguiLayer,
                                        const MaterialGraphDocument& document,
                                        const MaterialGraphCompileResult& compileResult,
                                        const MaterialGraphReadyGeneration* previous,
                                        std::shared_ptr<const MaterialGraphReadyGeneration>& outGeneration,
                                        MaterialGraphDiagnostic* outError) {
            if (!compileResult.Target.Native) {
                return MaterialGraphCompileQueue::FinalizeGeneration(
                    document, compileResult, previous, outGeneration, outError);
            }
            bool ok = false;
            if (!ExecuteOnRHIOwnerThread(imguiLayer, [&]() {
                    ok = MaterialGraphCompileQueue::FinalizeGeneration(
                        document, compileResult, previous, outGeneration, outError);
                })) {
                if (outError) {
                    outError->Code = "MG_RELOAD_DEVICE";
                    outError->Message = "Native material target requires RHI owner-thread finalization.";
                }
                return false;
            }
            return ok;
        }
    } // namespace

    void MaterialGraphStudioPanel::Shutdown() {
        m_CompileQueue.Shutdown();
        m_IsCompiling = false;
        m_PendingJobID = 0;
        m_PendingCompileRevision = 0;
        m_ActivePreviewRevision = 0;
        ShutdownPreviewScene();
        if (m_ActivePreviewGeneration || !m_DeferredRetirements.empty()) {
            ExecuteOnRHIOwnerThread(m_ImGuiLayer, [&]() {
                if (RHI::RHIDevice::Get().IsNativeReady() && RHI::RHIDevice::Get().IsOwnerThread()) {
                    RHI::RHIDevice::Get().WaitIdle();
                }
                m_ActivePreviewGeneration.reset();
                m_DeferredRetirements.clear();
            });
            m_ActivePreviewGeneration.reset();
            m_DeferredRetirements.clear();
        }
        ReleasePinnedDependencies();
        m_LastPreviewRenderCpuMs.reset();
    }

    std::string MaterialGraphStudioPanel::ClassifyStage(const MaterialGraphDiagnostic& diagnostic) {
        if (!diagnostic.Stage.empty()) return diagnostic.Stage;
        const std::string_view code = diagnostic.Code;
        if (code == "MG_OPENGL_UNSUPPORTED" || code == "MG_SHADER_FORMAT" ||
            code == "MG_SHADER_COMPILER" || code == "MG_COMPILER_UNAVAILABLE" ||
            code == "MG_DXC_INIT" || code == "MG_RELOAD_DEVICE" || code == "MG_RELOAD_IDENTITY") {
            return "Route";
        }
        if (code.rfind("MG_HLSL", 0) == 0) return "Lowering";
        if (code.rfind("MG_TEXTURE", 0) == 0 || code.rfind("MG_RESOURCE", 0) == 0 || code == "MG_SAMPLER_GPU") {
            return "Resources";
        }
        if (code == "MG_LAYOUT" || code == "MG_RELOAD_LAYOUT") return "Layout";
        if (code == "MG_RELOAD_PIPELINE") return "NativePipeline";
        if (code.rfind("MG_DXC_", 0) == 0 || code.rfind("MG_SLANG_", 0) == 0) return "ShaderCompile";
        return "Validation";
    }

    uint64_t MaterialGraphStudioPanel::CurrentDeviceEpoch() const {
        const auto& device = RHI::RHIDevice::Get();
        return device.IsNativeReady() ? device.GetEpoch() : 0;
    }

    MaterialGraphTarget MaterialGraphStudioPanel::EffectiveTarget() const {
        MaterialGraphTarget target = m_Target;
        if (!m_FollowDeviceTarget) {
            return target;
        }
        const auto& device = RHI::RHIDevice::Get();
        if (device.IsNativeReady()) {
            target.Backend = device.GetBackend();
            if (target.Backend == RHI::RHIType::Vulkan) {
                target.Native = true;
                target.Format = RHI::RHIShaderFormat::SPIRV;
            } else if (target.Backend == RHI::RHIType::Direct3D12) {
                target.Native = true;
                target.Format = RHI::RHIShaderFormat::DXIL;
            } else {
                target.Native = false;
            }
        } else {
            target.Native = false;
            target.Backend = RHI::RHIType::None;
        }
        return target;
    }

    bool MaterialGraphStudioPanel::IsGenerationCompatible(const MaterialGraphReadyGeneration& generation,
                                                          const MaterialGraphTarget& target,
                                                          uint64_t deviceEpoch) const {
        if (generation.Target.Format != target.Format) {
            return false;
        }
        if (target.Native) {
            return generation.Target.Native && generation.Native &&
                   generation.DeviceEpoch == deviceEpoch &&
                   generation.Target.Backend == target.Backend;
        }
        return true;
    }

    void MaterialGraphStudioPanel::StampPreviewCompletionToken(RHI::RHICompletionToken token) {
        if (token.Epoch == 0 && token.Value == 0) return;
        if (token.Epoch != m_LastPreviewToken.Epoch || token.Value > m_LastPreviewToken.Value) {
            m_LastPreviewToken = token;
        }
    }

    void MaterialGraphStudioPanel::PruneRetiredGenerations() {
        if (m_DeferredRetirements.empty()) return;
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) {
            m_DeferredRetirements.clear();
            return;
        }
        ExecuteOnRHIOwnerThread(m_ImGuiLayer, [&]() {
            auto& ownerDevice = RHI::RHIDevice::Get();
            if (!ownerDevice.IsNativeReady()) {
                m_DeferredRetirements.clear();
                return;
            }
            ownerDevice.PollCompletedSubmissions();
            const uint64_t currentEpoch = ownerDevice.GetEpoch();
            m_DeferredRetirements.erase(
                std::remove_if(m_DeferredRetirements.begin(), m_DeferredRetirements.end(),
                    [&](const DeferredPreviewRetirement& entry) {
                        if (!entry.Generation || !entry.Generation->Native) return true;
                        if (entry.Generation->DeviceEpoch != currentEpoch) return true;
                        return ownerDevice.IsCompleted(entry.Token);
                    }),
                m_DeferredRetirements.end());
        });
    }

    void MaterialGraphStudioPanel::RetireActivePreviewGeneration() {
        if (!m_ActivePreviewGeneration) return;
        auto& device = RHI::RHIDevice::Get();
        if (device.IsNativeReady() && m_ActivePreviewGeneration->Native) {
            RHI::RHICompletionToken token{m_ActivePreviewGeneration->DeviceEpoch, 0};
            if (m_LastPreviewToken.Epoch == token.Epoch && m_LastPreviewToken.Value > token.Value) {
                token = m_LastPreviewToken;
            }
            ExecuteOnRHIOwnerThread(m_ImGuiLayer, [&]() {
                auto& ownerDevice = RHI::RHIDevice::Get();
                if (!ownerDevice.IsNativeReady()) return;
                const auto latest = ownerDevice.GetLastSubmittedToken();
                if (latest.Epoch == token.Epoch && latest.Value > token.Value) {
                    token = latest;
                }
            });
            m_DeferredRetirements.push_back({token, std::move(m_ActivePreviewGeneration)});
        }
        if (m_ActivePreviewGeneration) {
            ExecuteOnRHIOwnerThread(m_ImGuiLayer, [&]() {
                m_ActivePreviewGeneration.reset();
            });
            m_ActivePreviewGeneration.reset();
        }
        m_ActivePreviewRevision = 0;
        PruneRetiredGenerations();
    }

    void MaterialGraphStudioPanel::CancelAsyncAndResetPreview(bool clearDiagnostics) {
        if (m_IsCompiling || m_PendingJobID != 0 || m_CompileQueue.HasPendingWork()) {
            if (m_IsCompiling || m_PendingJobID != 0) {
                ++m_DiscardedStaleCount;
            }
            m_CompileQueue.CancelAll();
        }
        m_IsCompiling = false;
        m_PendingJobID = 0;
        m_PendingCompileRevision = 0;
        m_LastQueuedSemanticFingerprint.clear();
        m_LastQueuedTarget = {};
        m_LastQueuedDeviceEpoch = 0;
        m_PreviewingNodeID.reset();
        m_PreviewingPinName.clear();
        m_PinnedDiagnosticRevision.reset();
        m_LastFailedRevision.reset();
        m_FocusedDiagnosticField.clear();
        RetireActivePreviewGeneration();
        m_LastProgram.reset();
        ReleasePinnedDependencies();
        if (clearDiagnostics) {
            m_Diagnostics.clear();
        }
    }

    void MaterialGraphStudioPanel::PopulateWarningsFromCompiled(const CompiledMaterialGraphProgram& program,
                                                              const MaterialGraphResourceSet* resources,
                                                              uint64_t revision) {
        for (const auto& w : program.Graph.Warnings) {
            m_Diagnostics.push_back({"Warning", ClassifyStage(w), revision, w.Code, w.Message, w.NodeID, w.Field});
        }
        if (resources) {
            for (const auto& w : resources->Warnings) {
                m_Diagnostics.push_back({"Warning", ClassifyStage(w), revision, w.Code, w.Message, w.NodeID, w.Field});
            }
        }
    }

    void MaterialGraphStudioPanel::SetCompileTarget(MaterialGraphTarget target) {
        m_FollowDeviceTarget = false;
        if (m_Target == target) return;
        m_Target = target;
        const uint64_t epoch = CurrentDeviceEpoch();
        if (m_ActivePreviewGeneration && !IsGenerationCompatible(*m_ActivePreviewGeneration, m_Target, epoch)) {
            RetireActivePreviewGeneration();
            m_LastProgram.reset();
        }
        RequestAsyncCompile(true);
    }

    void MaterialGraphStudioPanel::UseActiveDeviceTarget() {
        m_FollowDeviceTarget = true;
        const auto target = EffectiveTarget();
        const uint64_t epoch = CurrentDeviceEpoch();
        if (m_ActivePreviewGeneration && !IsGenerationCompatible(*m_ActivePreviewGeneration, target, epoch)) {
            RetireActivePreviewGeneration();
            m_LastProgram.reset();
        }
        RequestAsyncCompile(true);
    }

    void MaterialGraphStudioPanel::SetCompilerBackend(MaterialGraphCompilerBackend backend) {
        if (m_Target.Compiler == backend) return;
        m_Target.Compiler = backend;
        RequestAsyncCompile(true);
    }

    void MaterialGraphStudioPanel::SetHLSLRegistry(MaterialHLSLRegistry registry) {
        m_HLSLRegistry = std::move(registry);
        m_LastQueuedSemanticFingerprint.clear();
        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
    }

    std::string MaterialGraphStudioPanel::EffectiveSemanticFingerprint() const {
        std::string semantic = MaterialGraphCompileQueue::ComputeSemanticFingerprint(m_Session.Document());
        if (m_PreviewingNodeID && m_Session.FindNode(*m_PreviewingNodeID)) {
            semantic += "|solo:" + std::to_string(*m_PreviewingNodeID) + "." + m_PreviewingPinName;
        }
        return semantic;
    }

    MaterialGraphDocument MaterialGraphStudioPanel::BuildNodePreviewDocument(const MaterialGraphDocument& source,
                                                                             uint64_t nodeID,
                                                                             std::string_view pinName) {
        MaterialGraphDocument preview = source;
        MaterialGraphNode* targetNode = nullptr;
        MaterialGraphNode* outputNode = nullptr;
        uint64_t maxNodeID = 0u;
        for (auto& n : preview.Nodes) {
            maxNodeID = std::max(maxNodeID, n.ID);
            if (n.ID == nodeID) targetNode = &n;
            if (n.Type == "PBRMasterOutput") outputNode = &n;
        }
        if (!targetNode || !outputNode || targetNode == outputNode || targetNode->Outputs.empty()) {
            return preview;
        }

        const MaterialGraphPin* chosenPin = nullptr;
        if (!pinName.empty()) {
            for (const auto& p : targetNode->Outputs) {
                if (p.Name == pinName) {
                    chosenPin = &p;
                    break;
                }
            }
        }
        if (!chosenPin) {
            chosenPin = &targetNode->Outputs.front();
        }
        const std::string chosenPinName = chosenPin->Name;
        const MaterialValueType chosenType = chosenPin->Type;

        preview.SurfaceType = "Opaque";
        preview.CullMode = "Back";
        preview.DepthWrite = true;

        preview.Connections.erase(
            std::remove_if(preview.Connections.begin(), preview.Connections.end(),
                [outID = outputNode->ID](const MaterialGraphConnection& c) {
                    return c.To.NodeID == outID;
                }),
            preview.Connections.end());

        auto makeVal = [](MaterialValueType t, std::initializer_list<float> comps) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(comps.begin(), comps.end());
            return v;
        };
        outputNode->Inputs = {
            {"BaseColor", MaterialValueType::Float3, makeVal(MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}), {}},
            {"Metallic", MaterialValueType::Float, makeVal(MaterialValueType::Float, {0.0f}), {}},
            {"Roughness", MaterialValueType::Float, makeVal(MaterialValueType::Float, {1.0f}), {}},
            {"Normal", MaterialValueType::Float3, makeVal(MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}), {}},
            {"Emission", MaterialValueType::Float3, makeVal(MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}), {}},
            {"AO", MaterialValueType::Float, makeVal(MaterialValueType::Float, {1.0f}), {}}
        };

        const uint64_t outID = outputNode->ID;
        if (chosenType == MaterialValueType::Float || chosenType == MaterialValueType::Float3) {
            preview.Connections.push_back({{nodeID, chosenPinName}, {outID, "Emission"}, {}});
        } else if (chosenType == MaterialValueType::Float2) {
            const uint64_t splitID = maxNodeID + 1u;
            const uint64_t combineID = maxNodeID + 2u;
            MaterialGraphNode splitNode{};
            splitNode.ID = splitID;
            splitNode.Type = "Split";
            splitNode.Inputs = {{"in", MaterialValueType::Float2, makeVal(MaterialValueType::Float2, {0.0f, 0.0f}), {}}};
            splitNode.Outputs = {{"r", MaterialValueType::Float, {}}, {"g", MaterialValueType::Float, {}}};

            MaterialGraphNode combineNode{};
            combineNode.ID = combineID;
            combineNode.Type = "Combine";
            combineNode.Inputs = {
                {"r", MaterialValueType::Float, makeVal(MaterialValueType::Float, {0.0f}), {}},
                {"g", MaterialValueType::Float, makeVal(MaterialValueType::Float, {0.0f}), {}},
                {"b", MaterialValueType::Float, makeVal(MaterialValueType::Float, {0.0f}), {}},
                {"a", MaterialValueType::Float, makeVal(MaterialValueType::Float, {1.0f}), {}}
            };
            combineNode.Outputs = {
                {"rgba", MaterialValueType::Float4, {}},
                {"rgb", MaterialValueType::Float3, {}},
                {"rg", MaterialValueType::Float2, {}}
            };
            preview.Nodes.push_back(std::move(splitNode));
            preview.Nodes.push_back(std::move(combineNode));
            preview.Connections.push_back({{nodeID, chosenPinName}, {splitID, "in"}, {}});
            preview.Connections.push_back({{splitID, "r"}, {combineID, "r"}, {}});
            preview.Connections.push_back({{splitID, "g"}, {combineID, "g"}, {}});
            preview.Connections.push_back({{combineID, "rgb"}, {outID, "Emission"}, {}});
        } else if (chosenType == MaterialValueType::Float4) {
            const uint64_t swizzleID = maxNodeID + 1u;
            MaterialGraphNode swizzleNode{};
            swizzleNode.ID = swizzleID;
            swizzleNode.Type = "Swizzle";
            swizzleNode.Properties = {{"mask", std::string("xyz"), {}}};
            swizzleNode.Inputs = {{"in", MaterialValueType::Float4, makeVal(MaterialValueType::Float4, {0.0f, 0.0f, 0.0f, 1.0f}), {}}};
            swizzleNode.Outputs = {{"out", MaterialValueType::Float3, {}}};
            preview.Nodes.push_back(std::move(swizzleNode));
            preview.Connections.push_back({{nodeID, chosenPinName}, {swizzleID, "in"}, {}});
            preview.Connections.push_back({{swizzleID, "out"}, {outID, "Emission"}, {}});
        } else if (chosenType == MaterialValueType::MaterialAttributes) {
            const uint64_t breakID = maxNodeID + 1u;
            MaterialGraphNode breakNode{};
            breakNode.ID = breakID;
            breakNode.Type = "BreakMaterialAttributes";
            breakNode.Inputs = {{"attributes", MaterialValueType::MaterialAttributes, MaterialValue{MaterialValueType::MaterialAttributes, {}}, {}}};
            breakNode.Outputs = {
                {"BaseColor", MaterialValueType::Float3, {}},
                {"Metallic", MaterialValueType::Float, {}},
                {"Roughness", MaterialValueType::Float, {}},
                {"Normal", MaterialValueType::Float3, {}},
                {"Emission", MaterialValueType::Float3, {}},
                {"AO", MaterialValueType::Float, {}},
                {"Opacity", MaterialValueType::Float, {}},
                {"WorldPositionOffset", MaterialValueType::Float3, {}},
                {"Displacement", MaterialValueType::Float, {}},
                {"PixelDepthOffset", MaterialValueType::Float, {}}
            };
            preview.Nodes.push_back(std::move(breakNode));
            preview.Connections.push_back({{nodeID, chosenPinName}, {breakID, "attributes"}, {}});
            for (const char* attrPin : {"BaseColor", "Metallic", "Roughness", "Normal", "Emission", "AO"}) {
                preview.Connections.push_back({{breakID, attrPin}, {outID, attrPin}, {}});
            }
        }
        return preview;
    }

    bool MaterialGraphStudioPanel::StartPreviewingNode(uint64_t nodeID, std::string pinName) {
        const auto* node = m_Session.FindNode(nodeID);
        if (!node || node->Type == "PBRMasterOutput" || node->Outputs.empty()) {
            return false;
        }
        std::string resolvedPin;
        if (!pinName.empty()) {
            for (const auto& p : node->Outputs) {
                if (p.Name == pinName) {
                    resolvedPin = p.Name;
                    break;
                }
            }
        }
        if (resolvedPin.empty()) {
            resolvedPin = node->Outputs.front().Name;
        }
        m_PreviewingNodeID = nodeID;
        m_PreviewingPinName = std::move(resolvedPin);
        m_PreviewSceneDirty = true;
        m_PreviewHistoryReset = true;
        m_StatusBanner = "Solo previewing Node #" + std::to_string(nodeID) + "." + m_PreviewingPinName;
        m_StatusIsError = false;
        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
        return true;
    }

    void MaterialGraphStudioPanel::StopPreviewingNode() {
        if (!m_PreviewingNodeID.has_value()) return;
        m_PreviewingNodeID.reset();
        m_PreviewingPinName.clear();
        m_PreviewSceneDirty = true;
        m_PreviewHistoryReset = true;
        m_StatusBanner = "Stopped solo node preview";
        m_StatusIsError = false;
        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
    }

    namespace {
        MaterialPipelineLayoutStats InspectReflectedLayout(const RHI::RHIShaderReflection& reflection,
                                                             std::string label) {
            MaterialPipelineLayoutStats out{};
            out.LayoutLabel = std::move(label);
            out.MaxRootSignatureDwords = 64u;
            if (reflection.Resources.empty() && reflection.ConstantBuffers.empty()) {
                return out;
            }
            out.Available = true;
            uint32_t maxSpace = 0u;
            for (const auto& res : reflection.Resources) {
                maxSpace = std::max(maxSpace, res.Space + 1u);
                switch (res.Type) {
                    case RHI::RHIResourceType::Texture:
                        ++out.ReflectedTextures;
                        break;
                    case RHI::RHIResourceType::Sampler:
                        ++out.ReflectedSamplers;
                        break;
                    case RHI::RHIResourceType::ConstantBuffer:
                        ++out.ReflectedConstantBuffers;
                        break;
                    case RHI::RHIResourceType::StorageTexture:
                    case RHI::RHIResourceType::StructuredBuffer:
                    case RHI::RHIResourceType::StorageBuffer:
                        ++out.ReflectedStorageResources;
                        break;
                    default:
                        break;
                }
            }
            const auto autoLayout = reflection.BuildPipelineLayoutDesc(maxSpace);
            out.DescriptorSetCount = static_cast<uint32_t>(autoLayout.DescriptorSets.size());
            out.RootSignatureDwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
            return out;
        }
    } // namespace

    MaterialGraphShaderStats MaterialGraphStudioPanel::ComputeCurrentShaderStats() const {
        MaterialGraphShaderStats stats{};
        const auto& doc = m_Session.Document();
        uint32_t switchCount = 0u;
        for (const auto& n : doc.Nodes) {
            if (n.Type == "StaticSwitch") ++switchCount;
        }
        stats.StaticSwitchCount = switchCount;
        stats.StaticSwitchPermutations = (switchCount >= 16u) ? 65536u : (1u << switchCount);
        stats.SoloPreviewActive = m_PreviewingNodeID.has_value();

        if (!m_LastProgram) {
            return stats;
        }

        const auto& prog = *m_LastProgram;
        stats.HasCompiledProgram = true;
        stats.TargetFormatLabel = RHI::RHIShaderCompiler::FormatToString(prog.Fragment.Format);
        stats.VertexBytecodeBytes = prog.Vertex.GetSize();
        stats.FragmentBytecodeBytes = prog.Fragment.GetSize();
        stats.BindlessFragmentBytecodeBytes = prog.BindlessFragment.GetSize();
        stats.VisEvalBytecodeBytes = prog.VisMaterialEvalCS.GetSize();

        stats.BindlessEligible = prog.BindlessEligibility.Eligible;
        stats.BindlessReason = prog.BindlessEligibility.Eligible
            ? std::string("Eligible (Bindless Space9)")
            : (prog.BindlessEligibility.Reason.empty() ? std::string("Fixed Slots Fallback") : prog.BindlessEligibility.Reason);

        stats.VisBufferEligible = prog.VisMaterialEvalEligibility.Eligible;
        stats.VisBufferReason = prog.VisMaterialEvalEligibility.Eligible
            ? std::string("Eligible (VisBuffer Compute)")
            : (prog.VisMaterialEvalEligibility.Reason.empty()
                ? std::string("Forward+ Fallback")
                : prog.VisMaterialEvalEligibility.Reason);
        stats.HasVisWPO = prog.HasVisWPO;
        stats.HasVisCutout = prog.HasVisCutout;

        stats.ForwardLayout = InspectReflectedLayout(prog.Reflection, "Forward+");
        if (stats.VisBufferEligible) {
            stats.VisEvalLayout = InspectReflectedLayout(prog.VisMaterialEvalReflection, "VisBuffer Compute");
        }
        const MaterialPipelineLayoutStats bindlessLayout = stats.BindlessEligible
            ? InspectReflectedLayout(prog.BindlessReflection, "Bindless Forward+")
            : MaterialPipelineLayoutStats{};

        if (stats.VisEvalLayout.Available) {
            stats.ActiveVariantLabel = "VisBuffer Compute";
            stats.ActiveLayout = stats.VisEvalLayout;
        } else if (bindlessLayout.Available) {
            stats.ActiveVariantLabel = "Bindless Forward+";
            stats.ActiveLayout = bindlessLayout;
        } else {
            stats.ActiveVariantLabel = "Forward+ (Fixed Slots)";
            stats.ActiveLayout = stats.ForwardLayout;
        }

        stats.ReflectedTextureCount = stats.ActiveLayout.ReflectedTextures;
        stats.ReflectedSamplerCount = stats.ActiveLayout.ReflectedSamplers;
        stats.ActiveRootSignatureDwords = stats.ActiveLayout.RootSignatureDwords;
        stats.MaxRootSignatureDwords = stats.ActiveLayout.MaxRootSignatureDwords;

        stats.FragmentStats = RHI::RHIShaderCompiler::InspectBytecodeStats(prog.Fragment);
        if (prog.VisMaterialEvalCS.IsValid()) {
            stats.VisEvalStats = RHI::RHIShaderCompiler::InspectBytecodeStats(prog.VisMaterialEvalCS);
        }

        if (m_LastPreviewResult.Success && m_LastPreviewRenderCpuMs.has_value()) {
            stats.MeasuredTimingsAvailable = true;
            stats.PreviewCpuMs = *m_LastPreviewRenderCpuMs;
            stats.PreviewDrawCallCount = m_LastPreviewResult.DrawCallCount;
            stats.GpuPassTimingsAvailable = false;
            stats.PreviewGpuMs = 0.0;
        }
        return stats;
    }

    uint64_t MaterialGraphStudioPanel::RequestAsyncCompile(bool force) {
        if (m_PreviewingNodeID && !m_Session.FindNode(*m_PreviewingNodeID)) {
            m_PreviewingNodeID.reset();
            m_PreviewingPinName.clear();
        }
        const auto target = EffectiveTarget();
        const uint64_t epoch = CurrentDeviceEpoch();
        const uint64_t rev = m_Session.WorkingRevision();
        const std::string semantic = EffectiveSemanticFingerprint();

        if (!force && m_LastQueuedSemanticFingerprint == semantic &&
            m_LastQueuedTarget == target && m_LastQueuedDeviceEpoch == epoch) {
            return m_PendingJobID;
        }

        if (m_IsCompiling && m_PendingJobID != 0) {
            ++m_DiscardedStaleCount;
        }

        MaterialGraphCompileRequest request;
        request.WorkingRevision = rev;
        request.DeviceEpoch = epoch;
        request.Target = target;
        request.Document = m_PreviewingNodeID
            ? BuildNodePreviewDocument(m_Session.Document(), *m_PreviewingNodeID, m_PreviewingPinName)
            : m_Session.Document();
        request.NodeRegistry = m_Session.Registry();
        request.HLSLRegistry = m_HLSLRegistry;
        request.ResolveResources = true;

        m_PendingJobID = m_CompileQueue.Enqueue(std::move(request));
        m_PendingCompileRevision = rev;
        m_IsCompiling = (m_PendingJobID != 0);
        m_LastQueuedSemanticFingerprint = semantic;
        m_LastQueuedTarget = target;
        m_LastQueuedDeviceEpoch = epoch;
        m_HasValidationRun = true;
        m_LastValidatedRevision = rev;
        return m_PendingJobID;
    }

    bool MaterialGraphStudioPanel::PollAsyncCompile() {
        PruneRetiredGenerations();

        const auto target = EffectiveTarget();
        const uint64_t epoch = CurrentDeviceEpoch();
        if (m_ActivePreviewGeneration && !IsGenerationCompatible(*m_ActivePreviewGeneration, target, epoch)) {
            RetireActivePreviewGeneration();
            m_LastProgram.reset();
            if (m_AutoCompile) {
                RequestAsyncCompile(true);
            }
        }

        std::vector<MaterialGraphCompileResult> results;
        if (!m_CompileQueue.PollCompleted(results)) {
            return false;
        }

        bool processed = false;
        for (const auto& res : results) {
            const bool stale =
                res.JobID != m_PendingJobID ||
                res.WorkingRevision != m_Session.WorkingRevision() ||
                res.DocumentIdentity != m_Session.Document().Identity ||
                res.Target != target ||
                res.DeviceEpoch != epoch;
            if (stale) {
                ++m_DiscardedStaleCount;
                continue;
            }

            m_IsCompiling = false;
            m_PendingJobID = 0;
            m_PendingCompileRevision = 0;
            processed = true;

            if (m_PinnedDiagnosticRevision && *m_PinnedDiagnosticRevision == res.WorkingRevision) {
                continue;
            }

            if (!res.Success) {
                m_LastFailedRevision = res.WorkingRevision;
                m_Diagnostics.clear();
                const std::string stage = ClassifyStage(res.Error);
                m_Diagnostics.push_back({"Error", stage, res.WorkingRevision, res.Error.Code,
                                         res.Error.Message, res.Error.NodeID, res.Error.Field});
                m_StatusBanner = "[" + stage + " rev " + std::to_string(res.WorkingRevision) + "] " +
                                 res.Error.Code + ": " + res.Error.Message;
                m_StatusIsError = true;
                continue;
            }

            std::shared_ptr<const MaterialGraphReadyGeneration> nextGen;
            MaterialGraphDiagnostic finErr;
            if (!FinalizeCompiledGeneration(
                    m_ImGuiLayer, m_Session.Document(), res, m_ActivePreviewGeneration.get(), nextGen, &finErr)) {
                m_LastFailedRevision = res.WorkingRevision;
                m_Diagnostics.clear();
                const std::string stage = ClassifyStage(finErr);
                m_Diagnostics.push_back({"Error", stage, res.WorkingRevision, finErr.Code,
                                         finErr.Message, finErr.NodeID, finErr.Field});
                m_StatusBanner = "[" + stage + " rev " + std::to_string(res.WorkingRevision) + "] " +
                                 finErr.Code + ": " + finErr.Message;
                m_StatusIsError = true;
                continue;
            }

            RetireActivePreviewGeneration();
            m_ActivePreviewGeneration = std::move(nextGen);
            m_ActivePreviewRevision = res.WorkingRevision;
            m_PreviewHistoryReset = true;
            m_LastFailedRevision.reset();
            m_LastProgram = res.Program;
            m_HasValidationRun = true;
            m_LastValidatedRevision = res.WorkingRevision;
            m_Diagnostics.clear();
            PopulateWarningsFromCompiled(res.Program, &res.Resources, res.WorkingRevision);
            m_StatusBanner = "Preview ready (rev " + std::to_string(res.WorkingRevision) + ")";
            m_StatusIsError = false;
        }
        return processed;
    }

    void MaterialGraphStudioPanel::FlushAsyncCompile() {
        m_CompileQueue.WaitForIdle();
        PollAsyncCompile();
    }

    void MaterialGraphStudioPanel::RebuildCatalog() {
        m_Catalog.clear();
        struct Seed { const char* type; const char* cat; const char* kw; };
        const Seed builtins[] = {
            {"InputUV", "Input", "texcoord uv0"},
            {"Constant", "Input", "literal scalar vector color"},
            {"ParameterRef", "Parameters", "parameter uniform"},
            {"CollectionParameter", "Parameters", "mpc collection global weather"},
            {"StaticSwitch", "Control", "branch permutation switch"},
            {"NamedRerouteDeclaration", "Organization", "reroute portal declare"},
            {"NamedRerouteUsage", "Organization", "reroute portal use"},
            {"CommentBox", "Organization", "comment group note"},
            {"Add", "Math", "plus sum"},
            {"Subtract", "Math", "minus diff"},
            {"Multiply", "Math", "mul product"},
            {"OneMinus", "Math", "invert 1-x"},
            {"Clamp", "Math", "saturate bounds"},
            {"Power", "Math", "pow exponent"},
            {"Lerp", "Math", "mix blend linear"},
            {"Split", "Channel", "break components xyzw rgba"},
            {"Combine", "Channel", "make float2 float3 float4"},
            {"TilingAndOffset", "UV", "scale pan repeat"},
            {"SampleTexture2D", "Texture", "image map albedo normal"},
            {"TextureParameter2D", "Texture", "image map parameter override"},
            {"ParallaxOcclusionMapping", "Relief", "pom parallax height depth"},
            {"MakeMaterialAttributes", "Attributes", "struct layer bus"},
            {"BreakMaterialAttributes", "Attributes", "struct break unpack"},
            {"SetMaterialAttributes", "Attributes", "struct override mutate"},
            {"BlendMaterialAttributes", "Attributes", "struct blend height lerp"},
            {"UnpackNormal", "Normal", "tangent"},
            {"BlendNormal", "Normal", "rnm detail strength"},
            {"Fresnel", "Surface", "rim view grazing"},
            {"ParticleColor", "Particle", "vfx particle color rgba alpha"},
            {"ParticleAge", "Particle", "vfx particle age lifetime normalized seconds"},
            {"ParticleVelocity", "Particle", "vfx particle velocity speed direction"},
            {"ParticleRandom", "Particle", "vfx particle random hash seed"},
            {"ParticleCustomData", "Particle", "vfx particle custom data payload"},
            {"FlipbookUV", "Particle", "vfx particle flipbook subuv atlas blend"},
            {"SoftParticleFade", "Particle", "vfx particle soft depth fade intersection"},
            {"CameraDistanceFade", "Particle", "vfx particle camera distance near far fade"}
        };
        for (const auto& seed : builtins) {
            if (m_Session.Registry().Find(seed.type)) {
                m_Catalog.push_back({seed.type, seed.type, seed.cat, seed.kw, std::nullopt});
            }
        }
        for (const auto& param : m_Session.Document().Parameters) {
            if (m_Session.Registry().Find("ParameterRef")) {
                m_Catalog.push_back({"ParameterRef", "Param: " + param.Name, "Parameters",
                                     param.Name + " parameter ref", param.Name});
            }
        }
    }

    void MaterialGraphStudioPanel::RefreshPinnedDependencies() {
        std::set<std::string> deps;
        if (m_Session.FilePath() && !m_Session.FilePath()->empty()) {
            deps.insert(PathToUtf8(*m_Session.FilePath()));
        }
        for (const auto& node : m_Session.Document().Nodes) {
            for (const auto& prop : node.Properties) {
                if (prop.Name == "texturePath" || prop.Name == "collectionPath" || prop.Name == "functionPath") {
                    if (const auto* s = std::get_if<std::string>(&prop.Value); s && !s->empty()) {
                        deps.insert(*s);
                    }
                }
            }
        }
        m_PinnedDependencies.assign(deps.begin(), deps.end());
    }

    void MaterialGraphStudioPanel::ReleasePinnedDependencies() {
        m_PinnedDependencies.clear();
    }

    void MaterialGraphStudioPanel::NewDocument(const std::string& name) {
        CancelAsyncAndResetPreview(true);
        m_PreviewMapping = {};
        m_Session.NewDocument(name);
        RefreshPinnedDependencies();
        m_Canvas.SetSelection({});
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_PreviewSceneDirty = true;
        m_StatusBanner = "Created new Material Graph";
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshValidationIfNeeded();
        m_Canvas.FocusNode(1, 1.0f);
    }

    void MaterialGraphStudioPanel::FinalizeDocumentLoad(const std::string& statusBanner) {
        m_PreviewMapping = {};
        m_Canvas.SetSelection({});
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_PreviewSceneDirty = true;
        m_StatusBanner = statusBanner;
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshPinnedDependencies();
        RefreshValidationIfNeeded();
        if (!m_Session.Document().Nodes.empty()) {
            m_Canvas.FrameAll(BuildCanvasModel());
        }
        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
    }

    bool MaterialGraphStudioPanel::OpenDocument(const std::filesystem::path& path, std::string* outError) {
        CancelAsyncAndResetPreview(true);
        MaterialGraphDiagnostic diag;
        if (!m_Session.OpenDocument(path, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            m_Diagnostics = {{"Error", ClassifyStage(diag), m_Session.WorkingRevision(),
                              diag.Code, diag.Message, diag.NodeID, diag.Field}};
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        FinalizeDocumentLoad("Opened " + PathToUtf8(path.filename()));
        return true;
    }

    bool MaterialGraphStudioPanel::OpenSeededDocument(MaterialGraphDocument document, const std::string& statusMessage) {
        CancelAsyncAndResetPreview(true);
        MaterialGraphDiagnostic diag;
        const std::string docName = document.Name;
        if (!m_Session.LoadDocument(std::move(document), std::nullopt, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            m_Diagnostics = {{"Error", ClassifyStage(diag), m_Session.WorkingRevision(),
                              diag.Code, diag.Message, diag.NodeID, diag.Field}};
            return false;
        }
        FinalizeDocumentLoad(statusMessage.empty()
            ? ("Opened Material Graph copy: " + docName)
            : statusMessage);
        return true;
    }

    bool MaterialGraphStudioPanel::SaveDocument(std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.Save(&diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        if (m_Session.FilePath()) {
            if (RenderService::Get().IsInitialized()) {
                ImGuiLayer::ExecuteOnActiveOwnerThread([path = *m_Session.FilePath()] {
                    if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                        RenderService::Get().ClearPublishedMaterialGraph(path);
                    }
                });
            }
            if (m_OnPublished) {
                m_OnPublished(*m_Session.FilePath());
            }
        }
        m_StatusBanner = m_Session.FilePath()
            ? ("Saved " + PathToUtf8(m_Session.FilePath()->filename()))
            : "Saved";
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::SaveDocumentAs(const std::filesystem::path& path, std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.SaveAs(path, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        if (RenderService::Get().IsInitialized()) {
            ImGuiLayer::ExecuteOnActiveOwnerThread([path] {
                if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                    RenderService::Get().ClearPublishedMaterialGraph(path);
                }
            });
        }
        if (m_OnPublished) {
            m_OnPublished(path);
        }
        m_StatusBanner = "Saved " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::DiscardChanges(std::string* outError) {
        CancelAsyncAndResetPreview(true);
        MaterialGraphDiagnostic diag;
        if (!m_Session.DiscardChanges(&diag)) {
            if (outError) *outError = diag.Message;
            return false;
        }
        if (m_Session.FilePath()) {
            if (RenderService::Get().IsInitialized()) {
                ImGuiLayer::ExecuteOnActiveOwnerThread([path = *m_Session.FilePath()] {
                    if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                        RenderService::Get().ClearPublishedMaterialGraph(path);
                    }
                });
            }
            if (m_OnPublished) {
                m_OnPublished(*m_Session.FilePath());
            }
        }
        m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_PreviewSceneDirty = true;
        m_StatusBanner = "Discarded unsaved changes";
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshValidationIfNeeded();
        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
        return true;
    }

    void MaterialGraphStudioPanel::RelocateCleanDocument(const std::filesystem::path& path) {
        m_Session.RelocateCleanPath(path);
    }

    void MaterialGraphStudioPanel::RefreshValidationIfNeeded() {
        const uint64_t rev = m_Session.WorkingRevision();
        const auto target = EffectiveTarget();
        const uint64_t epoch = CurrentDeviceEpoch();
        const bool needsOpenAutoCompile = m_IsOpen && m_AutoCompile && m_LastQueuedSemanticFingerprint.empty();

        if (!needsOpenAutoCompile && m_HasValidationRun && rev == m_LastValidatedRevision &&
            target == m_LastQueuedTarget && epoch == m_LastQueuedDeviceEpoch) {
            return;
        }

        if (m_PinnedDiagnosticRevision && *m_PinnedDiagnosticRevision != rev) {
            m_PinnedDiagnosticRevision.reset();
        }
        if (m_PinnedDiagnosticRevision && *m_PinnedDiagnosticRevision == rev) {
            return;
        }

        const std::string semantic = EffectiveSemanticFingerprint();
        const bool semanticOrTargetChanged =
            semantic != m_LastQueuedSemanticFingerprint ||
            target != m_LastQueuedTarget ||
            epoch != m_LastQueuedDeviceEpoch;

        m_HasValidationRun = true;
        m_LastValidatedRevision = rev;

        if (!semanticOrTargetChanged && m_HasValidationRun) {
            // Layout-only change (e.g., node drag): keep current preview/diagnostics without triggering recompile.
            return;
        }

        m_FocusedDiagnosticField.clear();
        m_Diagnostics.clear();

        MaterialGraphIR ir;
        MaterialGraphDiagnostic diag;
        if (!m_Session.Validate(ir, &diag)) {
            if (m_IsCompiling || m_PendingJobID != 0) {
                ++m_DiscardedStaleCount;
                m_CompileQueue.CancelAll();
                m_IsCompiling = false;
                m_PendingJobID = 0;
                m_PendingCompileRevision = 0;
            }
            m_LastQueuedSemanticFingerprint = semantic;
            m_LastQueuedTarget = target;
            m_LastQueuedDeviceEpoch = epoch;
            m_LastFailedRevision = rev;
            m_Diagnostics.push_back({"Error", ClassifyStage(diag), rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            return;
        }

        MaterialHLSLSource hlsl;
        if (!MaterialGraphHLSL::Lower(m_Session.Document(), hlsl, &diag, m_Session.Registry(), m_HLSLRegistry)) {
            if (m_IsCompiling || m_PendingJobID != 0) {
                ++m_DiscardedStaleCount;
                m_CompileQueue.CancelAll();
                m_IsCompiling = false;
                m_PendingJobID = 0;
                m_PendingCompileRevision = 0;
            }
            m_LastQueuedSemanticFingerprint = semantic;
            m_LastQueuedTarget = target;
            m_LastQueuedDeviceEpoch = epoch;
            m_LastFailedRevision = rev;
            m_Diagnostics.push_back({"Error", ClassifyStage(diag), rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            return;
        }
        for (const auto& w : hlsl.Warnings) {
            m_Diagnostics.push_back({"Warning", ClassifyStage(w), rev, w.Code, w.Message, w.NodeID, w.Field});
        }

        if (m_IsOpen && m_AutoCompile) {
            RequestAsyncCompile(true);
        }
    }

    bool MaterialGraphStudioPanel::Apply(RHI::RHIShaderFormat format) {
        if (m_IsCompiling || m_PendingJobID != 0) {
            ++m_DiscardedStaleCount;
            m_CompileQueue.CancelAll();
            m_IsCompiling = false;
            m_PendingJobID = 0;
            m_PendingCompileRevision = 0;
        }
        m_PinnedDiagnosticRevision.reset();

        const uint64_t rev = m_Session.WorkingRevision();
        const uint64_t epoch = CurrentDeviceEpoch();
        MaterialGraphTarget target = EffectiveTarget();
        target.Format = format;
        if (target.Native &&
            ((target.Backend == RHI::RHIType::Vulkan) != (format == RHI::RHIShaderFormat::SPIRV))) {
            target.Native = false;
            target.Backend = RHI::RHIType::None;
        }

        m_Diagnostics.clear();
        CompiledMaterialGraphProgram compiled;
        MaterialGraphDiagnostic diag;
        if (!MaterialGraphProgram::Compile(m_Session.Document(), target.Format, compiled, &diag,
                                           m_Session.Registry(), m_HLSLRegistry,
                                           target.Compiler, target.Backend)) {
            m_LastFailedRevision = rev;
            const std::string stage = ClassifyStage(diag);
            m_Diagnostics.push_back({"Error", stage, rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            m_StatusBanner = "[" + stage + " rev " + std::to_string(rev) + "] Compile failed: " +
                             diag.Code + " - " + diag.Message;
            m_StatusIsError = true;
            return false;
        }

        MaterialGraphCompileResult syncResult;
        syncResult.JobID = m_PendingJobID;
        syncResult.WorkingRevision = rev;
        syncResult.DeviceEpoch = epoch;
        syncResult.DocumentIdentity = m_Session.Document().Identity;
        syncResult.Target = target;
        syncResult.Program = compiled;

        std::vector<std::string> liveSymbols;
        liveSymbols.reserve(compiled.BindingPlan.Textures.size());
        for (const auto& t : compiled.BindingPlan.Textures) liveSymbols.push_back(t.ResourceName);
        const std::span<const std::string> liveSpan(liveSymbols);
        if (!MaterialGraphResources::Resolve(m_Session.Document(), compiled.Graph, syncResult.Resources, &diag, &liveSpan)) {
            m_LastFailedRevision = rev;
            const std::string stage = ClassifyStage(diag);
            m_Diagnostics.push_back({"Error", stage, rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            m_StatusBanner = "[" + stage + " rev " + std::to_string(rev) + "] Resource failed: " +
                             diag.Code + " - " + diag.Message;
            m_StatusIsError = true;
            return false;
        }
        syncResult.Success = true;

        std::shared_ptr<const MaterialGraphReadyGeneration> nextGen;
        if (!FinalizeCompiledGeneration(
                m_ImGuiLayer, m_Session.Document(), syncResult, m_ActivePreviewGeneration.get(), nextGen, &diag)) {
            m_LastFailedRevision = rev;
            const std::string stage = ClassifyStage(diag);
            m_Diagnostics.push_back({"Error", stage, rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            m_StatusBanner = "[" + stage + " rev " + std::to_string(rev) + "] Finalize failed: " +
                             diag.Code + " - " + diag.Message;
            m_StatusIsError = true;
            return false;
        }

        PopulateWarningsFromCompiled(compiled, &syncResult.Resources, rev);
        RefreshPinnedDependencies();
        RetireActivePreviewGeneration();
        m_ActivePreviewGeneration = std::move(nextGen);
        m_ActivePreviewRevision = rev;
        m_PreviewHistoryReset = true;
        m_LastFailedRevision.reset();
        m_LastProgram = std::move(compiled);
        m_HasValidationRun = true;
        m_LastValidatedRevision = rev;
        m_LastQueuedSemanticFingerprint = MaterialGraphCompileQueue::ComputeSemanticFingerprint(m_Session.Document());
        m_LastQueuedTarget = target;
        m_LastQueuedDeviceEpoch = epoch;
        m_StatusBanner = "Applied compiled program (" + std::to_string(m_LastProgram->Graph.Parameters.size()) + " params)";
        m_StatusIsError = false;
        if (m_Session.FilePath()) {
            if (RenderService::Get().IsInitialized()) {
                ImGuiLayer::ExecuteOnActiveOwnerThread([path = *m_Session.FilePath(), doc = m_Session.Document()] {
                    if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                        RenderService::Get().PublishMaterialGraph(path, doc);
                    }
                });
            }
            if (m_OnPublished) {
                m_OnPublished(*m_Session.FilePath());
            }
        }
        if (m_OnApplied) {
            m_OnApplied(*m_LastProgram);
        }
        return true;
    }

    bool MaterialGraphStudioPanel::RenameParameterAtomic(std::string_view oldName,
                                                         std::string_view newName,
                                                         std::string* outError) {
        MaterialGraphDocument checkDoc = m_Session.Document();
        std::vector<MaterialGraphInstance> checkInstances = m_PreviewInstances;
        MaterialGraphDiagnostic diag;
        if (!RenameMaterialGraphParameter(checkDoc, oldName, newName, checkInstances, &diag, m_Session.Registry())) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        if (!m_Session.RenameParameter(oldName, newName, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        m_PreviewInstances = std::move(checkInstances);
        RebuildCatalog();
        m_StatusBanner = "Renamed parameter '" + std::string(oldName) + "' -> '" + std::string(newName) + "'";
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::TrySetNodeProperty(uint64_t nodeID,
                                                      std::string_view propertyName,
                                                      MaterialNodePropertyValue value) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.SetNodeProperty(nodeID, propertyName, std::move(value), &diag)) {
            const uint64_t targetNode = diag.NodeID ? diag.NodeID : nodeID;
            const uint64_t rev = m_Session.WorkingRevision();
            m_PinnedDiagnosticRevision = rev;
            m_Diagnostics = {{"Error", ClassifyStage(diag), rev, diag.Code, diag.Message, targetNode, diag.Field}};
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            m_HasValidationRun = true;
            m_LastValidatedRevision = rev;
            return false;
        }
        m_PinnedDiagnosticRevision.reset();
        return true;
    }


    void MaterialGraphStudioPanel::TickBackground() {
        if (!m_IsOpen) {
            return;
        }
        PollAsyncCompile();
        RefreshValidationIfNeeded();
    }

    void MaterialGraphStudioPanel::RenderWorkspaceContents() {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
            if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                if (m_Session.Undo()) {
                    m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                    RebuildCatalog();
                }
            } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)))) {
                if (m_Session.Redo()) {
                    m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                    RebuildCatalog();
                }
            } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                TriggerSaveOrSaveAs();
            }
        }

        RenderToolbar();
        ImGui::Separator();
        RenderBlackboardAndPalette();
        ImGui::SameLine();
        RenderCanvasAndDiagnostics();
        ImGui::SameLine();
        RenderInspector();
        RefreshValidationIfNeeded();
    }

    void MaterialGraphStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) {
            if (m_IsOpen) {
                m_IsOpen = false;
                m_CompileQueue.CancelAll();
                m_IsCompiling = false;
                m_PendingJobID = 0;
                m_PendingCompileRevision = 0;
            }
            return;
        }
        m_IsOpen = true;
        TickBackground();

        std::string title = "Material Graph Studio - " + m_Session.Document().Name;
        if (m_Session.IsDirty()) title += "*";
        title += "###MaterialGraphStudio";

        ImGui::SetNextWindowSize(ImVec2(1280.0f, 760.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title.c_str(), p_open)) {
            RenderWorkspaceContents();
        }
        ImGui::End();

        if (p_open && !*p_open) {
            m_IsOpen = false;
            m_CompileQueue.CancelAll();
            m_IsCompiling = false;
            m_PendingJobID = 0;
            m_PendingCompileRevision = 0;
        }
    }

    void MaterialGraphStudioPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID) {
        m_IsOpen = true;
        TickBackground();

        std::string title = "##MaterialGraphWorkspace";
        if (!windowID.empty()) {
            title.push_back('_');
            title.append(windowID);
        }

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        if (const ImGuiViewport* mainVp = ImGui::GetMainViewport()) {
            ImGui::SetNextWindowViewport(mainVp->ID);
        }

        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgVoid);
        if (ImGui::Begin(title.c_str(), nullptr, flags)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

} // namespace Kite
