#include <Axle/MaterialGraphStudioPanel.hpp>
#include <Axle/EditorIcons.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/EditorWidgets.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/Components.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/MaterialGraphHLSL.hpp>
#include <Axle/Path.hpp>
#include <Axle/PlatformUtils.hpp>
#include <Axle/PrimitiveMesh.hpp>
#include <Axle/RenderBackendPolicy.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneRenderBridge.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Axle {
namespace {

    const char* ValueTypeLabel(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return "Float";
            case MaterialValueType::Float2: return "Float2";
            case MaterialValueType::Float3: return "Float3";
            case MaterialValueType::Float4: return "Float4";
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
        }
        return 0;
    }

    size_t ValueWidth(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 1;
            case MaterialValueType::Float2: return 2;
            case MaterialValueType::Float3: return 3;
            case MaterialValueType::Float4: return 4;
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

}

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
        if (Window::HasActiveContext() && !RHI::RHIDevice::Get().IsNativeReady() && !m_PreviewFramebuffer) {
            FramebufferSpecification spec;
            spec.Width = std::max(1u, m_PreviewWidth);
            spec.Height = std::max(1u, m_PreviewHeight);
            m_PreviewFramebuffer = Framebuffer::Create(spec);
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

    void MaterialGraphStudioPanel::Shutdown() {
        m_CompileQueue.Shutdown();
        m_IsCompiling = false;
        m_PendingJobID = 0;
        m_PendingCompileRevision = 0;
        m_ActivePreviewGeneration.reset();
        m_ActivePreviewRevision = 0;
        ShutdownPreviewScene();
        if (!m_DeferredRetirements.empty()) {
            if (RHI::RHIDevice::Get().IsNativeReady() && RHI::RHIDevice::Get().IsOwnerThread()) {
                RHI::RHIDevice::Get().WaitIdle();
            }
            m_DeferredRetirements.clear();
        }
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
        device.PollCompletedSubmissions();
        const uint64_t currentEpoch = device.GetEpoch();
        m_DeferredRetirements.erase(
            std::remove_if(m_DeferredRetirements.begin(), m_DeferredRetirements.end(),
                [&](const DeferredPreviewRetirement& entry) {
                    if (!entry.Generation || !entry.Generation->Native) return true;
                    if (entry.Generation->DeviceEpoch != currentEpoch) return true;
                    return device.IsCompleted(entry.Token);
                }),
            m_DeferredRetirements.end());
    }

    void MaterialGraphStudioPanel::RetireActivePreviewGeneration() {
        if (!m_ActivePreviewGeneration) return;
        auto& device = RHI::RHIDevice::Get();
        if (device.IsNativeReady() && m_ActivePreviewGeneration->Native) {
            RHI::RHICompletionToken token{m_ActivePreviewGeneration->DeviceEpoch, 0};
            if (m_LastPreviewToken.Epoch == token.Epoch && m_LastPreviewToken.Value > token.Value) {
                token = m_LastPreviewToken;
            }
            const auto latest = device.GetLastSubmittedToken();
            if (latest.Epoch == token.Epoch && latest.Value > token.Value) {
                token = latest;
            }
            m_DeferredRetirements.push_back({token, std::move(m_ActivePreviewGeneration)});
        }
        m_ActivePreviewGeneration.reset();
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
        m_PinnedDiagnosticRevision.reset();
        m_LastFailedRevision.reset();
        m_FocusedDiagnosticField.clear();
        RetireActivePreviewGeneration();
        m_LastProgram.reset();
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

    uint64_t MaterialGraphStudioPanel::RequestAsyncCompile(bool force) {
        const auto target = EffectiveTarget();
        const uint64_t epoch = CurrentDeviceEpoch();
        const uint64_t rev = m_Session.WorkingRevision();
        const std::string semantic = MaterialGraphCompileQueue::ComputeSemanticFingerprint(m_Session.Document());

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
        request.Document = m_Session.Document();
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
            if (!MaterialGraphCompileQueue::FinalizeGeneration(
                    m_Session.Document(), res, m_ActivePreviewGeneration.get(), nextGen, &finErr)) {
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

    void MaterialGraphStudioPanel::NewDocument(const std::string& name) {
        CancelAsyncAndResetPreview(true);
        m_Session.NewDocument(name);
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
        m_Canvas.SetSelection({});
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_PreviewSceneDirty = true;
        m_StatusBanner = statusBanner;
        m_StatusIsError = false;
        RebuildCatalog();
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
            if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                RenderService::Get().ClearPublishedMaterialGraph(*m_Session.FilePath());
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
        if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
            RenderService::Get().ClearPublishedMaterialGraph(path);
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
            if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                RenderService::Get().ClearPublishedMaterialGraph(*m_Session.FilePath());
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

        const std::string semantic = MaterialGraphCompileQueue::ComputeSemanticFingerprint(m_Session.Document());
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
        if (!MaterialGraphCompileQueue::FinalizeGeneration(
                m_Session.Document(), syncResult, m_ActivePreviewGeneration.get(), nextGen, &diag)) {
            m_LastFailedRevision = rev;
            const std::string stage = ClassifyStage(diag);
            m_Diagnostics.push_back({"Error", stage, rev, diag.Code, diag.Message, diag.NodeID, diag.Field});
            m_StatusBanner = "[" + stage + " rev " + std::to_string(rev) + "] Finalize failed: " +
                             diag.Code + " - " + diag.Message;
            m_StatusIsError = true;
            return false;
        }

        PopulateWarningsFromCompiled(compiled, &syncResult.Resources, rev);
        RetireActivePreviewGeneration();
        m_ActivePreviewGeneration = std::move(nextGen);
        m_ActivePreviewRevision = rev;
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
            if (RenderService::Get().IsInitialized() && RenderService::Get().IsOwnerThread()) {
                RenderService::Get().PublishMaterialGraph(*m_Session.FilePath(), m_Session.Document());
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

    void MaterialGraphStudioPanel::FocusDiagnostic(size_t index) {
        if (index >= m_Diagnostics.size()) return;
        const auto& diag = m_Diagnostics[index];
        m_FocusedDiagnosticField = diag.Field;
        if (diag.NodeID != 0 && m_Session.FindNode(diag.NodeID)) {
            m_Session.SetSelection({diag.NodeID});
            m_Canvas.SetSelection({diag.NodeID});
            m_Canvas.FocusNode(diag.NodeID, 1.0f);
        } else {
            m_StatusBanner = "[" + (diag.Stage.empty() ? std::string("Diagnostic") : diag.Stage) +
                             " rev " + std::to_string(diag.Revision) + "] " + diag.Message;
            m_StatusIsError = (diag.Severity == "Error");
        }
    }

    uint64_t MaterialGraphStudioPanel::DropPayloadAtScreenPos(std::string_view payloadType,
                                                              std::string_view payloadData,
                                                              ImVec2 screenPos) {
        const ImVec2 gp = m_Canvas.ScreenToGraph(screenPos);
        return HandleDropPayload(payloadType, payloadData, {gp.x, gp.y});
    }

    uint64_t MaterialGraphStudioPanel::CreateNodeFromEntry(const NodeCanvasCreateEntry& entry,
                                                           std::array<float, 2> graphPos,
                                                           const std::optional<NodeCanvasPendingLink>& pendingLink) {
        std::vector<MaterialNodeProperty> attrs;
        if (entry.ParameterName) {
            attrs.push_back({"parameter", *entry.ParameterName, {}});
        } else if (entry.TypeID == "ParameterRef" && !m_Session.Document().Parameters.empty()) {
            attrs.push_back({"parameter", m_Session.Document().Parameters.front().Name, {}});
        }

        MaterialGraphDiagnostic diag;
        const uint64_t createdID = m_Session.AddNode(entry.TypeID, graphPos, std::nullopt, {}, std::move(attrs), &diag);
        if (!createdID) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            return 0;
        }
        m_Canvas.SetSelection({createdID});

        if (pendingLink) {
            if (const auto* node = m_Session.FindNode(createdID)) {
                if (pendingLink->SourceIsOutput && !node->Inputs.empty()) {
                    m_Session.ConnectPins({pendingLink->SourceNodeID, pendingLink->SourcePin},
                                          {createdID, node->Inputs.front().Name}, true, &diag);
                } else if (!pendingLink->SourceIsOutput && !node->Outputs.empty()) {
                    m_Session.ConnectPins({createdID, node->Outputs.front().Name},
                                          {pendingLink->SourceNodeID, pendingLink->SourcePin}, true, &diag);
                }
            }
        }
        return createdID;
    }

    uint64_t MaterialGraphStudioPanel::HandleDropPayload(std::string_view payloadType,
                                                         std::string_view payloadData,
                                                         std::array<float, 2> graphPos) {
        if (payloadType == "AXLE_MAT_PARAM") {
            const std::string paramName(payloadData);
            if (!m_Session.FindParameter(paramName)) {
                m_StatusBanner = "Unknown dropped parameter '" + paramName + "'";
                m_StatusIsError = true;
                return 0;
            }
            NodeCanvasCreateEntry entry{"ParameterRef", "Param: " + paramName, "Parameters", {}, paramName};
            return CreateNodeFromEntry(entry, graphPos, std::nullopt);
        }
        if (payloadType == "AXLE_NODE_TYPE") {
            NodeCanvasCreateEntry entry{std::string(payloadData), std::string(payloadData), {}, {}, std::nullopt};
            return CreateNodeFromEntry(entry, graphPos, std::nullopt);
        }
        return 0;
    }

    NodeCanvasModel MaterialGraphStudioPanel::BuildCanvasModel() const {
        NodeCanvasModel model;
        const auto& doc = m_Session.Document();
        const auto& sel = m_Canvas.SelectedNodeIDs();

        for (const auto& node : doc.Nodes) {
            NodeCanvasNode view;
            view.ID = node.ID;
            view.Title = node.Type;
            if (node.Type == "ParameterRef") {
                for (const auto& a : node.Attributes) {
                    if (a.Name == "parameter") {
                        if (const auto* s = std::get_if<std::string>(&a.Value)) {
                            view.Title = "Param: " + *s;
                        }
                    }
                }
            } else if (node.Type == "SampleTexture2D") {
                for (const auto& p : node.Properties) {
                    if (p.Name == "texturePath") {
                        if (const auto* s = std::get_if<std::string>(&p.Value); s && !s->empty()) {
                            view.Title = "Tex: " + PathToUtf8(PathFromUtf8(*s).filename());
                        }
                    }
                }
            }

            view.Position = node.EditorPosition;
            view.HeaderColor = HeaderColorForNode(node, m_Session.Registry());
            view.Selected = std::find(sel.begin(), sel.end(), node.ID) != sel.end();

            for (const auto& d : m_Diagnostics) {
                if (d.NodeID == node.ID && d.Severity == "Error") {
                    view.HasError = true;
                    view.DiagnosticText = d.Message;
                    break;
                }
            }

            for (const auto& pin : node.Inputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.To.NodeID == node.ID && c.To.Pin == pin.Name; });
                const char* tag = ValueTypeLabel(pin.Type);
                NodeCanvasPin np;
                np.Name = pin.Name;
                np.TypeTag = tag;
                np.Color = NodeCanvasWidget::ColorForValueTypeTag(tag);
                np.Connected = connected;
                if (!connected && pin.Default && !pin.Default->Components.empty()) {
                    np.InlineSummary = FormatDefaultSummary(*pin.Default);
                    np.EditableDefault = true;
                    np.ComponentCount = static_cast<int>(pin.Default->Components.size());
                    for (size_t k = 0; k < std::min<size_t>(4, pin.Default->Components.size()); ++k) {
                        np.DefaultValues[k] = pin.Default->Components[k];
                    }
                }
                view.Inputs.push_back(std::move(np));
            }

            for (const auto& pin : node.Outputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.From.NodeID == node.ID && c.From.Pin == pin.Name; });
                const char* tag = ValueTypeLabel(pin.Type);
                view.Outputs.push_back({pin.Name, tag, NodeCanvasWidget::ColorForValueTypeTag(tag), connected, {}, false, 0, {}});
            }
            model.Nodes.push_back(std::move(view));
        }

        for (const auto& conn : doc.Connections) {
            ImU32 wireCol = IM_COL32(208, 214, 224, 255);
            if (const auto* fromNode = m_Session.FindNode(conn.From.NodeID)) {
                for (const auto& outPin : fromNode->Outputs) {
                    if (outPin.Name == conn.From.Pin) {
                        wireCol = NodeCanvasWidget::ColorForValueTypeTag(ValueTypeLabel(outPin.Type));
                        break;
                    }
                }
            }
            model.Wires.push_back({conn.From.NodeID, conn.From.Pin, conn.To.NodeID, conn.To.Pin, wireCol, false});
        }

        model.Catalog = m_Catalog;
        return model;
    }

    NodeCanvasCallbacks MaterialGraphStudioPanel::BuildCanvasCallbacks() {
        NodeCanvasCallbacks cb;
        cb.OnBeginMove = [this] { m_Session.BeginDrag("Move Nodes"); };
        cb.OnMoveNodes = [this](const auto& updates) { m_Session.SetNodePositions(updates); };
        cb.OnEndMove = [this](bool cancelled) {
            if (cancelled) m_Session.CancelTransaction();
            else m_Session.CommitDrag();
        };
        cb.OnSelectionChanged = [this](const auto& ids) { m_Session.SetSelection(ids); };
        cb.OnDeleteSelected = [this](const auto& ids) {
            MaterialGraphDiagnostic diag;
            if (!m_Session.RemoveNodes(ids, &diag)) {
                m_StatusBanner = diag.Message;
                m_StatusIsError = true;
            } else {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
            }
        };
        cb.CanConnect = [this](uint64_t fromNode, std::string_view fromPin,
                               uint64_t toNode, std::string_view toPin,
                               std::string* outReason) {
            MaterialGraphDiagnostic diag;
            const bool ok = m_Session.CanConnect({fromNode, std::string(fromPin)},
                                                 {toNode, std::string(toPin)}, &diag);
            if (!ok && outReason) *outReason = diag.Message;
            return ok;
        };
        cb.OnConnect = [this](uint64_t fromNode, std::string_view fromPin,
                              uint64_t toNode, std::string_view toPin,
                              std::string* outReason) {
            MaterialGraphDiagnostic diag;
            const bool ok = m_Session.ConnectPins({fromNode, std::string(fromPin)},
                                                  {toNode, std::string(toPin)}, true, &diag);
            if (!ok && outReason) *outReason = diag.Message;
            return ok;
        };
        cb.OnDisconnectPin = [this](uint64_t nodeID, bool isOutput, std::string_view pinName) {
            if (isOutput) return false;
            return m_Session.DisconnectInput({nodeID, std::string(pinName)});
        };
        cb.OnBeginPinEdit = [this] { m_Session.BeginTransaction("Edit Pin Default"); };
        cb.OnEditPinDefault = [this](uint64_t nodeID, std::string_view pinName,
                                     std::array<float, 4> vals, int componentCount) {
            const MaterialValueType type = ValueTypeFromIndex(std::clamp(componentCount - 1, 0, 3));
            std::vector<float> comps(vals.begin(), vals.begin() + std::clamp(componentCount, 1, 4));
            m_Session.SetPinDefault(nodeID, pinName, MaterialValue{type, std::move(comps)});
        };
        cb.OnEndPinEdit = [this](bool cancelled) {
            if (cancelled) m_Session.CancelTransaction();
            else m_Session.CommitTransaction();
        };
        cb.OnCreateNode = [this](const NodeCanvasCreateEntry& entry,
                                 std::array<float, 2> graphPos,
                                 std::optional<NodeCanvasPendingLink> pendingLink) {
            return CreateNodeFromEntry(entry, graphPos, pendingLink);
        };
        cb.OnDropPayload = [this](std::string_view type,
                                  std::string_view data,
                                  std::array<float, 2> graphPos) {
            return HandleDropPayload(type, data, graphPos);
        };
        return cb;
    }

    void MaterialGraphStudioPanel::TriggerSaveOrSaveAs() {
        if (m_Session.FilePath()) {
            SaveDocument();
            return;
        }
        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
        std::string chosen = FileDialogs::SaveFile("Material Graph (*.axleasset)\0*.axleasset\0", root.c_str(), "axleasset");
        if (!chosen.empty()) {
            SaveDocumentAs(PathFromUtf8(chosen));
        } else {
            CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                           PathToUtf8(FileSystem::GetAssetDirectory() / (m_Session.Document().Name + ".axleasset")));
            m_OpenSaveAsPopup = true;
        }
    }

    void MaterialGraphStudioPanel::RenderToolbar() {
        if (ImGui::Button(AXLE_ICON_SAVE " Save")) {
            TriggerSaveOrSaveAs();
        }
        ImGui::SameLine();
        if (ImGui::Button(AXLE_ICON_SAVE_ALL " Save As")) {
            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
            std::string chosen = FileDialogs::SaveFile("Material Graph (*.axleasset)\0*.axleasset\0", root.c_str(), "axleasset");
            if (!chosen.empty()) {
                SaveDocumentAs(PathFromUtf8(chosen));
            } else {
                CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                               m_Session.FilePath() ? PathToUtf8(*m_Session.FilePath()) : "NewMaterialGraph.axleasset");
                m_OpenSaveAsPopup = true;
            }
        }
        ImGui::SameLine();
        if (EditorWidgets::AccentButton(AXLE_ICON_CHECK " Apply", EditorTheme::PlayGreen)) {
            Apply(EffectiveTarget().Format);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanUndo());
        if (ImGui::Button(AXLE_ICON_UNDO " Undo")) {
            if (m_Session.Undo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanRedo());
        if (ImGui::Button(AXLE_ICON_REDO " Redo")) {
            if (m_Session.Redo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(AXLE_ICON_MAXIMIZE " Frame All")) {
            m_Canvas.FrameAll(BuildCanvasModel());
        }
        ImGui::SameLine();
        const char* compilerItems[] = {"DXC", "Slang"};
        int compilerIdx = (m_Target.Compiler == MaterialGraphCompilerBackend::Slang) ? 1 : 0;
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::Combo("##MGCompiler", &compilerIdx, compilerItems, 2)) {
            SetCompilerBackend(compilerIdx == 1 ? MaterialGraphCompilerBackend::Slang
                                                : MaterialGraphCompilerBackend::DXC);
        }
        ImGui::SameLine();
        const auto activeTarget = EffectiveTarget();
        ImGui::TextDisabled("[%s]", TargetFormatLabel(activeTarget.Format));
        ImGui::SameLine();
        if (m_IsCompiling) {
            ImGui::TextColored(ImVec4(0.45f, 0.78f, 0.98f, 1.0f),
                               "[Compiling rev %llu...]",
                               static_cast<unsigned long long>(m_PendingCompileRevision));
        } else if (m_LastFailedRevision) {
            if (m_ActivePreviewGeneration) {
                ImGui::TextColored(ImVec4(0.96f, 0.56f, 0.34f, 1.0f),
                                   "[Failed rev %llu | Retained rev %llu]",
                                   static_cast<unsigned long long>(*m_LastFailedRevision),
                                   static_cast<unsigned long long>(m_ActivePreviewRevision));
            } else {
                ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.40f, 1.0f),
                                   "[Failed rev %llu]",
                                   static_cast<unsigned long long>(*m_LastFailedRevision));
            }
        } else if (m_ActivePreviewGeneration) {
            ImGui::TextColored(ImVec4(0.45f, 0.86f, 0.56f, 1.0f),
                               "[Ready rev %llu]",
                               static_cast<unsigned long long>(m_ActivePreviewRevision));
        } else {
            ImGui::TextDisabled("[Idle]");
        }
        ImGui::SameLine();
        ImGui::TextColored(m_Session.IsDirty() ? ImVec4(0.98f, 0.76f, 0.34f, 1.0f) : ImVec4(0.45f, 0.86f, 0.56f, 1.0f),
                           m_Session.IsDirty() ? "[Modified]" : "[Clean]");
        if (m_Session.FilePath()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", PathToUtf8(m_Session.FilePath()->filename()).c_str());
        }
        if (!m_StatusBanner.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(m_StatusIsError ? ImVec4(0.95f, 0.42f, 0.42f, 1.0f) : ImVec4(0.68f, 0.82f, 0.96f, 1.0f),
                               "| %s", m_StatusBanner.c_str());
        }

        if (m_OpenSaveAsPopup) {
            ImGui::OpenPopup("Save Material Graph As###MGStudioSaveAs");
            m_OpenSaveAsPopup = false;
        }
        if (ImGui::BeginPopupModal("Save Material Graph As###MGStudioSaveAs", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::InputText("Path", m_SavePathBuf, sizeof(m_SavePathBuf));
            if (ImGui::Button("Save File")) {
                if (SaveDocumentAs(PathFromUtf8(m_SavePathBuf))) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void MaterialGraphStudioPanel::RenderBlackboardAndPalette() {
        if (!ImGui::BeginChild("##MGLeftPane", ImVec2(260.0f, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }

        if (ImGui::CollapsingHeader("Blackboard (Parameters)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SetNextItemWidth(135.0f);
            ImGui::InputTextWithHint("##NewParamName", "Parameter...", m_NewParamName, sizeof(m_NewParamName));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(68.0f);
            const char* typeItems[] = {"Float", "Float2", "Float3", "Float4"};
            ImGui::Combo("##NewParamType", &m_NewParamTypeIdx, typeItems, 4);
            if (ImGui::Button("Add Parameter")) {
                const MaterialValueType vt = ValueTypeFromIndex(m_NewParamTypeIdx);
                MaterialValue def{vt, std::vector<float>(ValueWidth(vt), 0.0f)};
                MaterialGraphDiagnostic diag;
                if (m_Session.AddParameter(m_NewParamName, std::move(def), &diag)) {
                    RebuildCatalog();
                    m_StatusBanner = "Added parameter '" + std::string(m_NewParamName) + "'";
                    m_StatusIsError = false;
                } else {
                    m_StatusBanner = diag.Message;
                    m_StatusIsError = true;
                }
            }

            ImGui::Separator();
            const auto paramsCopy = m_Session.Document().Parameters;
            for (size_t i = 0; i < paramsCopy.size(); ++i) {
                const auto& param = paramsCopy[i];
                ImGui::PushID(static_cast<int>(i));

                if (m_RenamingParam == param.Name) {
                    ImGui::SetNextItemWidth(160.0f);
                    const bool commit = ImGui::InputText("##RenameParam", m_RenameParamBuf, sizeof(m_RenameParamBuf),
                                                         ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("OK") || commit) {
                        RenameParameterAtomic(param.Name, m_RenameParamBuf);
                        m_RenamingParam.clear();
                    }
                } else {
                    const std::string label = param.Name + " (" + ValueTypeLabel(param.Default.Type) + ")";
                    ImGui::Selectable(label.c_str(), false);
                    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                        ImGui::SetDragDropPayload("AXLE_MAT_PARAM", param.Name.c_str(), param.Name.size() + 1);
                        ImGui::Text("Parameter: %s", param.Name.c_str());
                        ImGui::EndDragDropSource();
                    }
                    if (ImGui::BeginPopupContextItem("##ParamCtx")) {
                        if (ImGui::MenuItem("Rename")) {
                            m_RenamingParam = param.Name;
                            CopyBufferSafe(m_RenameParamBuf, sizeof(m_RenameParamBuf), param.Name);
                        }
                        if (ImGui::MenuItem("Add ParameterRef to Graph")) {
                            CreateNodeFromEntry({"ParameterRef", param.Name, "Parameters", {}, param.Name},
                                                {180.0f, 100.0f + static_cast<float>(i) * 40.0f}, std::nullopt);
                        }
                        if (ImGui::MenuItem("Remove (with Refs)")) {
                            MaterialGraphDiagnostic diag;
                            if (!m_Session.RemoveParameter(param.Name, true, &diag)) {
                                m_StatusBanner = diag.Message;
                                m_StatusIsError = true;
                            } else {
                                RebuildCatalog();
                            }
                        }
                        ImGui::EndPopup();
                    }
                }

                // Inline default value editor for Parameter
                MaterialValue editVal = param.Default;
                bool edited = false;
                ImGui::SetNextItemWidth(-1.0f);
                if (editVal.Type == MaterialValueType::Float) {
                    edited = ImGui::DragFloat("##ParamVal", &editVal.Components[0], 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float2) {
                    edited = ImGui::DragFloat2("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float3) {
                    edited = ImGui::DragFloat3("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float4) {
                    edited = ImGui::DragFloat4("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                }
                if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Parameter Default");
                if (edited) m_Session.SetParameterDefault(param.Name, editVal);
                if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();

                ImGui::PopID();
            }
        }

        ImGui::Separator();
        if (ImGui::CollapsingHeader("Node Palette", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##PaletteFilter", "Filter nodes...", m_PaletteFilter, sizeof(m_PaletteFilter));
            const std::string_view filter{m_PaletteFilter};
            for (size_t i = 0; i < m_Catalog.size(); ++i) {
                const auto& entry = m_Catalog[i];
                if (entry.ParameterName) continue;
                if (!ContainsCaseInsensitive(entry.DisplayName, filter) &&
                    !ContainsCaseInsensitive(entry.Category, filter) &&
                    !ContainsCaseInsensitive(entry.Keywords, filter)) {
                    continue;
                }
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable((entry.DisplayName + "##Pal").c_str())) {
                    CreateNodeFromEntry(entry, {260.0f, 120.0f + static_cast<float>(m_Session.Document().Nodes.size()) * 24.0f},
                                        std::nullopt);
                }
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("AXLE_NODE_TYPE", entry.TypeID.c_str(), entry.TypeID.size() + 1);
                    ImGui::Text("Add %s", entry.DisplayName.c_str());
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
        }

        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::RenderCanvasAndDiagnostics() {
        const float diagHeight = 112.0f;
        const float rightReserved = 290.0f + ImGui::GetStyle().ItemSpacing.x;
        if (!ImGui::BeginChild("##MGCenterPane", ImVec2(-rightReserved, 0.0f), ImGuiChildFlags_None)) {
            ImGui::EndChild();
            return;
        }

        const float canvasAvailH = std::max(120.0f, ImGui::GetContentRegionAvail().y - diagHeight - 6.0f);
        if (ImGui::BeginChild("##MGCavasHost", ImVec2(0.0f, canvasAvailH), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
            const ImVec2 hostOrigin = ImGui::GetCursorScreenPos();
            const ImVec2 hostSize = ImGui::GetContentRegionAvail();
            const ImVec2 hostMax(hostOrigin.x + std::max(1.0f, hostSize.x),
                                 hostOrigin.y + std::max(1.0f, hostSize.y));
            const auto model = BuildCanvasModel();
            const auto callbacks = BuildCanvasCallbacks();
            m_Canvas.Draw("##MaterialGraphCanvas", model, callbacks);
            RenderFloatingPreviewOverlay(hostOrigin, hostMax);
        }
        ImGui::EndChild();

        if (ImGui::BeginChild("##MGDiagPane", ImVec2(0.0f, diagHeight), ImGuiChildFlags_Borders)) {
            ImGui::TextDisabled("Diagnostics (%zu)", m_Diagnostics.size());
            ImGui::Separator();
            if (m_Diagnostics.empty()) {
                ImGui::TextColored(ImVec4(0.46f, 0.86f, 0.56f, 1.0f), "No errors or warnings.");
            } else {
                for (size_t i = 0; i < m_Diagnostics.size(); ++i) {
                    const auto& d = m_Diagnostics[i];
                    ImGui::PushID(static_cast<int>(i));
                    const ImVec4 col = (d.Severity == "Error")
                        ? ImVec4(0.95f, 0.40f, 0.40f, 1.0f)
                        : ImVec4(0.96f, 0.78f, 0.36f, 1.0f);
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    std::string rowText = "[Rev " + std::to_string(d.Revision) + "]";
                    if (!d.Stage.empty()) rowText += " [" + d.Stage + "]";
                    rowText += " [" + d.Code + "] ";
                    if (d.NodeID != 0) {
                        rowText += "Node #" + std::to_string(d.NodeID);
                        if (!d.Field.empty()) rowText += "." + d.Field;
                        rowText += ": ";
                    } else if (!d.Field.empty()) {
                        rowText += d.Field + ": ";
                    }
                    rowText += d.Message;
                    if (ImGui::Selectable(rowText.c_str())) {
                        FocusDiagnostic(i);
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::RenderDocumentInspector() {
        const auto& doc = m_Session.Document();
        MaterialGraphDocumentSettings settings{doc.Name, doc.ShadingModel, doc.SurfaceType, doc.CullMode, doc.DepthWrite};
        bool changed = false;

        char nameBuf[128]{};
        CopyBufferSafe(nameBuf, sizeof(nameBuf), settings.Name);
        if (ImGui::InputText("Graph Name", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
            if (nameBuf[0] != '\0') {
                settings.Name = nameBuf;
                changed = true;
            }
        }

        const char* surfaceItems[] = {"Opaque", "Cutout", "Transparent", "Additive"};
        int surfaceIdx = 0;
        for (int i = 0; i < 4; ++i) {
            if (settings.SurfaceType == surfaceItems[i]) { surfaceIdx = i; break; }
        }
        if (ImGui::Combo("Surface Type", &surfaceIdx, surfaceItems, 4)) {
            settings.SurfaceType = surfaceItems[surfaceIdx];
            if (settings.SurfaceType == "Transparent" || settings.SurfaceType == "Additive") {
                settings.DepthWrite = false;
            }
            changed = true;
        }

        const char* cullItems[] = {"Back", "Front", "None"};
        int cullIdx = (settings.CullMode == "Front") ? 1 : (settings.CullMode == "None") ? 2 : 0;
        if (ImGui::Combo("Cull Mode", &cullIdx, cullItems, 3)) {
            settings.CullMode = cullItems[cullIdx];
            changed = true;
        }

        if (ImGui::Checkbox("Depth Write", &settings.DepthWrite)) {
            changed = true;
        }

        if (changed) {
            MaterialGraphDiagnostic diag;
            if (!m_Session.SetDocumentSettings(settings, &diag)) {
                m_StatusBanner = diag.Message;
                m_StatusIsError = true;
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Shading Model: %s", doc.ShadingModel.c_str());
        ImGui::TextDisabled("Nodes: %zu | Wires: %zu | Params: %zu",
                            doc.Nodes.size(), doc.Connections.size(), doc.Parameters.size());
    }

    void MaterialGraphStudioPanel::RenderNodeInspector(uint64_t nodeID) {
        const auto* node = m_Session.FindNode(nodeID);
        if (!node) return;
        const auto* def = m_Session.Registry().Find(node->Type);

        ImGui::Text("Node #%llu (%s)", static_cast<unsigned long long>(node->ID), node->Type.c_str());
        ImGui::Separator();

        // Node Attributes (e.g. ParameterRef.parameter selector)
        if (def && def->ParameterAttribute) {
            std::string currentParam;
            for (const auto& a : node->Attributes) {
                if (a.Name == *def->ParameterAttribute) {
                    if (const auto* s = std::get_if<std::string>(&a.Value)) currentParam = *s;
                }
            }
            if (ImGui::BeginCombo("Parameter", currentParam.empty() ? "<None>" : currentParam.c_str())) {
                for (const auto& param : m_Session.Document().Parameters) {
                    const bool selected = (param.Name == currentParam);
                    if (ImGui::Selectable(param.Name.c_str(), selected)) {
                        MaterialGraphDiagnostic diag;
                        if (!m_Session.SetNodeAttribute(nodeID, *def->ParameterAttribute, param.Name, &diag)) {
                            m_StatusBanner = diag.Message;
                            m_StatusIsError = true;
                        }
                    }
                }
                ImGui::EndCombo();
            }
        }

        // Node Properties
        if (def) {
            for (const auto& propDef : def->Properties) {
                const MaterialNodePropertyValue* currentVal = nullptr;
                for (const auto& p : node->Properties) {
                    if (p.Name == propDef.Name) {
                        currentVal = &p.Value;
                        break;
                    }
                }
                ImGui::PushID(propDef.Name.c_str());
                if (propDef.AssetPath) {
                    std::string pathStr = (currentVal && std::holds_alternative<std::string>(*currentVal))
                        ? std::get<std::string>(*currentVal) : std::string{};
                    bool enabled = true;
                    m_TextureControls.TextureSlot(
                        propDef.Name.c_str(), pathStr, enabled,
                        [&](const std::string& picked) {
                            TrySetNodeProperty(nodeID, propDef.Name, picked);
                        },
                        false);
                } else if (propDef.Kind == MaterialPropertyKind::String && !propDef.AllowedStrings.empty()) {
                    std::string cur = (currentVal && std::holds_alternative<std::string>(*currentVal))
                        ? std::get<std::string>(*currentVal) : propDef.AllowedStrings.front();
                    if (ImGui::BeginCombo(propDef.Name.c_str(), cur.c_str())) {
                        for (const auto& opt : propDef.AllowedStrings) {
                            if (ImGui::Selectable(opt.c_str(), opt == cur)) {
                                TrySetNodeProperty(nodeID, propDef.Name, opt);
                            }
                        }
                        ImGui::EndCombo();
                    }
                } else if (propDef.Kind == MaterialPropertyKind::Boolean) {
                    bool b = (currentVal && std::holds_alternative<bool>(*currentVal)) ? std::get<bool>(*currentVal) : false;
                    if (ImGui::Checkbox(propDef.Name.c_str(), &b)) {
                        TrySetNodeProperty(nodeID, propDef.Name, b);
                    }
                } else if (propDef.Kind == MaterialPropertyKind::Number) {
                    MaterialValue mv = (currentVal && std::holds_alternative<MaterialValue>(*currentVal))
                        ? std::get<MaterialValue>(*currentVal)
                        : MaterialValue{propDef.NumberType, std::vector<float>(ValueWidth(propDef.NumberType), 0.0f)};
                    if (propDef.AllowAnyNumberType) {
                        const char* typeItems[] = {"Float", "Float2", "Float3", "Float4"};
                        int typeIdx = IndexFromValueType(mv.Type);
                        if (ImGui::Combo("Value Type", &typeIdx, typeItems, 4)) {
                            const MaterialValueType newT = ValueTypeFromIndex(typeIdx);
                            const size_t nw = ValueWidth(newT);
                            MaterialValue resized{newT, std::vector<float>(nw, mv.Components.empty() ? 0.0f : mv.Components[0])};
                            for (size_t k = 0; k < std::min(nw, mv.Components.size()); ++k) resized.Components[k] = mv.Components[k];
                            TrySetNodeProperty(nodeID, propDef.Name, std::move(resized));
                        }
                    }
                    bool changed = false;
                    if (mv.Type == MaterialValueType::Float) changed = ImGui::DragFloat(propDef.Name.c_str(), &mv.Components[0], 0.01f);
                    else if (mv.Type == MaterialValueType::Float2) changed = ImGui::DragFloat2(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    else if (mv.Type == MaterialValueType::Float3) changed = ImGui::DragFloat3(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    else changed = ImGui::DragFloat4(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Node Property");
                    if (changed) TrySetNodeProperty(nodeID, propDef.Name, mv);
                    if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();
                }
                if (!m_FocusedDiagnosticField.empty() && m_FocusedDiagnosticField == propDef.Name) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.96f, 0.46f, 0.36f, 1.0f), "[Diagnostic]");
                }
                ImGui::PopID();
            }
        }

        // SurfaceOutput signature profile switcher (Core vs Clearcoat/Anisotropy vs All)
        if (def && def->Role == MaterialNodeRole::SurfaceOutput && def->Signatures.size() > 1) {
            int currentProfile = 0;
            for (size_t i = 0; i < def->Signatures.size(); ++i) {
                if (def->Signatures[i].Inputs.size() == node->Inputs.size()) {
                    currentProfile = static_cast<int>(i);
                    break;
                }
            }
            auto profileLabel = [](size_t idx, size_t pinCount) -> const char* {
                if (idx == 0) return "Core PBR (6 pins)";
                if (idx == 1) return "Sheen, SSS & Optical (13 pins)";
                if (idx == 2) return "Coat & Anisotropy (10 pins)";
                if (idx == 3) return "Extended PBR (All 17 pins)";
                if (idx == 4) return "Optical & Refractive (21 pins)";
                return pinCount > 17 ? "Optical & Translucent (All pins)" : "Custom";
            };
            if (ImGui::BeginCombo("Surface Pins", profileLabel(static_cast<size_t>(currentProfile), node->Inputs.size()))) {
                for (size_t i = 0; i < def->Signatures.size(); ++i) {
                    const bool selected = (static_cast<int>(i) == currentProfile);
                    if (ImGui::Selectable(profileLabel(i, def->Signatures[i].Inputs.size()), selected)) {
                        MaterialGraphDiagnostic diag;
                        if (!m_Session.SetNodeSignature(nodeID, i, &diag)) {
                            m_StatusBanner = diag.Message;
                            m_StatusIsError = true;
                        }
                    }
                }
                ImGui::EndCombo();
            }
        }

        // Unconnected Input Defaults
        ImGui::Separator();
        ImGui::TextDisabled("Pin Defaults");
        for (const auto& pin : node->Inputs) {
            if (!pin.Default || pin.Default->Components.empty()) continue;
            const bool connected = std::any_of(m_Session.Document().Connections.begin(),
                                               m_Session.Document().Connections.end(),
                                               [&](const auto& c) { return c.To.NodeID == nodeID && c.To.Pin == pin.Name; });
            if (connected) continue;
            ImGui::PushID(pin.Name.c_str());
            MaterialValue mv = *pin.Default;
            bool changed = false;
            if (mv.Type == MaterialValueType::Float) changed = ImGui::DragFloat(pin.Name.c_str(), &mv.Components[0], 0.01f);
            else if (mv.Type == MaterialValueType::Float2) changed = ImGui::DragFloat2(pin.Name.c_str(), mv.Components.data(), 0.01f);
            else if (mv.Type == MaterialValueType::Float3) changed = ImGui::DragFloat3(pin.Name.c_str(), mv.Components.data(), 0.01f);
            else changed = ImGui::DragFloat4(pin.Name.c_str(), mv.Components.data(), 0.01f);
            if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Pin Default");
            if (changed) m_Session.SetPinDefault(nodeID, pin.Name, mv);
            if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();
            if (!m_FocusedDiagnosticField.empty() && m_FocusedDiagnosticField == pin.Name) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.96f, 0.46f, 0.36f, 1.0f), "[Diagnostic]");
            }
            ImGui::PopID();
        }
    }

    void MaterialGraphStudioPanel::RenderInspector() {
        if (!ImGui::BeginChild("##MGRightInspector", ImVec2(290.0f, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        ImGui::TextDisabled("Graph Inspector");
        ImGui::Separator();
        RenderDocumentInspector();
        const auto& sel = m_Session.SelectedNodeIDs();
        if (sel.size() == 1) {
            ImGui::Separator();
            RenderNodeInspector(sel.front());
        } else if (sel.size() > 1) {
            ImGui::Separator();
            ImGui::TextDisabled("%zu nodes selected", sel.size());
        }
        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::SetPreviewMeshType(PreviewMeshType type) {
        if (m_PreviewMeshType != type) {
            m_PreviewMeshType = type;
            m_PreviewObjectYaw = (type == PreviewMeshType::Plane) ? 0.0f : 30.0f;
            m_PreviewObjectPitch = (type == PreviewMeshType::Plane) ? 0.0f : -15.0f;
            m_PreviewZoom = 1.0f;
            m_PreviewPanOffset = glm::vec3(0.0f);
            if (type != PreviewMeshType::Custom) {
                m_PreviewCenter = glm::vec3(0.0f);
                m_PreviewMaxDim = 1.0f;
            }
            m_PreviewSceneDirty = true;
        }
    }

    bool MaterialGraphStudioPanel::LoadCustomPreviewMesh(const std::filesystem::path& meshPath) {
        if (meshPath.empty() || !std::filesystem::exists(meshPath)) {
            return false;
        }
        AxleLoadedPackage pkg = AssetSerializer::LoadPackage(meshPath);
        if (!pkg.Success || pkg.Parts.empty()) {
            return false;
        }
        glm::vec3 minBound(1e9f), maxBound(-1e9f);
        for (const auto& part : pkg.Parts) {
            if (!part.LoadedMesh.Success) continue;
            const glm::mat4 localMat = glm::translate(glm::mat4(1.0f), part.LocalTranslation)
                                     * glm::mat4_cast(part.LocalRotation)
                                     * glm::scale(glm::mat4(1.0f), part.LocalScale);
            for (const auto& v : part.LoadedMesh.SourceData.Vertices) {
                const glm::vec3 wv = glm::vec3(localMat * glm::vec4(v, 1.0f));
                minBound = glm::min(minBound, wv);
                maxBound = glm::max(maxBound, wv);
            }
        }
        if (minBound.x > maxBound.x) {
            minBound = glm::vec3(-0.5f);
            maxBound = glm::vec3(0.5f);
        }
        m_CustomMeshPath = meshPath;
        m_PreviewCenter = (minBound + maxBound) * 0.5f;
        const glm::vec3 size = maxBound - minBound;
        m_PreviewMaxDim = std::max({size.x, size.y, size.z, 0.05f});
        m_CustomMeshVAO = Window::HasActiveContext()
            ? CreateVertexArrayFromMeshSource(pkg.Parts[0].LoadedMesh.SourceData)
            : nullptr;
        m_PreviewMeshType = PreviewMeshType::Custom;
        m_PreviewObjectYaw = 30.0f;
        m_PreviewObjectPitch = -15.0f;
        m_PreviewZoom = 1.0f;
        m_PreviewPanOffset = glm::vec3(0.0f);
        m_PreviewSceneDirty = true;
        return true;
    }

    void MaterialGraphStudioPanel::SetPreviewEnvironmentMode(PreviewEnvironmentMode mode) {
        if (m_PreviewEnvironmentMode != mode) {
            m_PreviewEnvironmentMode = mode;
            m_PreviewHistoryReset = true;
            m_PreviewSceneDirty = true;
        }
    }

    void MaterialGraphStudioPanel::SetPreviewUseHDRISkybox(bool enabled) {
        if (m_PreviewUseHDRISkybox != enabled) {
            m_PreviewUseHDRISkybox = enabled;
            m_PreviewHistoryReset = true;
            m_PreviewSceneDirty = true;
        }
    }

    void MaterialGraphStudioPanel::SetPreviewHDRIPath(const std::filesystem::path& hdriPath) {
        m_PreviewHDRIPath = hdriPath;
        if (!hdriPath.empty()) {
            m_PreviewUseHDRISkybox = true;
            m_PreviewEnvironmentMode = PreviewEnvironmentMode::Studio;
        }
        m_PreviewHistoryReset = true;
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::SetPreviewSun(float azimuthDeg, float elevationDeg) {
        m_PreviewSunAzimuth = azimuthDeg;
        m_PreviewSunElevation = std::clamp(elevationDeg, 5.0f, 85.0f);
    }

    void MaterialGraphStudioPanel::SetPreviewBackdropOverride(std::optional<bool> forceBackdrop) {
        m_PreviewBackdropOverride = forceBackdrop;
        m_PreviewSceneDirty = true;
    }

    bool MaterialGraphStudioPanel::IsPreviewBackdropActive() const noexcept {
        if (m_PreviewBackdropOverride.has_value()) {
            return *m_PreviewBackdropOverride;
        }
        if (m_ActivePreviewGeneration && m_ActivePreviewGeneration->Program.SurfaceType == "Transparent") {
            return true;
        }
        return m_Session.Document().SurfaceType == "Transparent";
    }

    void MaterialGraphStudioPanel::SetPreviewSize(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(1u, width);
        m_PreviewHeight = std::max(1u, height);
    }

    void MaterialGraphStudioPanel::SetPreviewObjectAngles(float yawDeg, float pitchDeg) {
        m_PreviewObjectYaw = yawDeg;
        m_PreviewObjectPitch = std::clamp(pitchDeg, -85.0f, 85.0f);
    }

    void MaterialGraphStudioPanel::ResetPreviewCamera() {
        m_PreviewPitch = 0.0f;
        m_PreviewYaw = 0.0f;
        m_PreviewObjectPitch = (m_PreviewMeshType == PreviewMeshType::Plane) ? 0.0f : -15.0f;
        m_PreviewObjectYaw = (m_PreviewMeshType == PreviewMeshType::Plane) ? 0.0f : 30.0f;
        m_PreviewZoom = 1.0f;
        m_PreviewPanOffset = glm::vec3(0.0f);
        m_PreviewHistoryReset = true;
    }

    void MaterialGraphStudioPanel::ShutdownPreviewScene() {
        ClearMatchedSceneLighting();
        m_PreviewEntity = {};
        m_PreviewLight = {};
        m_PreviewFillLight = {};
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
        if (m_PreviewFramebuffer) {
            auto fbo = std::move(m_PreviewFramebuffer);
            if (m_DeferredRelease) {
                m_DeferredRelease([owner = std::move(fbo)] {});
            }
        }
        m_CustomMeshVAO.reset();
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::ClearMatchedSceneLighting() {
        if (m_PreviewScene) {
            auto& reg = m_PreviewScene->GetRegistry();
            for (Entity ent : m_MatchedEnvEntities) {
                if (ent && reg.valid(static_cast<entt::entity>(ent))) {
                    m_PreviewScene->DestroyEntity(ent);
                }
            }
        }
        m_MatchedEnvEntities.clear();
        m_HasMatchedSceneLights = false;
    }

    PerspectiveCamera MaterialGraphStudioPanel::BuildPreviewCamera(float aspect) const {
        const float pitchRad = glm::radians(m_PreviewPitch);
        const float yawRad = glm::radians(m_PreviewYaw);
        const float distance = m_PreviewMaxDim * 3.0f;
        const glm::vec3 camPos(
            distance * std::cos(pitchRad) * std::sin(yawRad),
            distance * std::sin(pitchRad),
            distance * std::cos(pitchRad) * std::cos(yawRad));
        PerspectiveCamera camera(45.0f, std::max(0.01f, aspect), 0.05f, distance * 8.0f);
        const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        camera.SetViewMatrix(view, camPos);
        return camera;
    }

    glm::mat4 MaterialGraphStudioPanel::GetPreviewObjectTransform() const {
        const float cameraYaw = glm::radians(m_PreviewYaw);
        const glm::vec3 cameraRight(std::cos(cameraYaw), 0.0f, -std::sin(cameraYaw));
        glm::quat rotation = glm::angleAxis(glm::radians(m_PreviewObjectPitch), cameraRight)
                           * glm::angleAxis(glm::radians(m_PreviewObjectYaw), glm::vec3(0.0f, 1.0f, 0.0f));
        if (m_PreviewMeshType == PreviewMeshType::Plane) {
            rotation *= glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        }
        const float meshScale = (m_PreviewMeshType == PreviewMeshType::Cube) ? (2.0f / 3.0f) : 1.0f;
        const float scale = meshScale / std::max(0.05f, m_PreviewZoom);
        const glm::vec3 translation = m_PreviewPanOffset -
            (m_PreviewMeshType == PreviewMeshType::Custom ? (rotation * (m_PreviewCenter * scale)) : glm::vec3(0.0f));
        return glm::translate(glm::mat4(1.0f), translation)
             * glm::mat4_cast(rotation)
             * glm::scale(glm::mat4(1.0f), glm::vec3(scale));
    }

    RHI::RHITexture* MaterialGraphStudioPanel::GetPreviewColorTexture() const {
        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            return m_PreviewRHIViewport->GetColorTexture();
        }
        if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            return m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
        }
        return nullptr;
    }

    void MaterialGraphStudioPanel::SyncPreviewMaterialComponent() {
        if (!m_PreviewScene || !m_PreviewEntity || !m_PreviewScene->GetRegistry().valid(static_cast<entt::entity>(m_PreviewEntity))) {
            return;
        }
        if (!m_PreviewEntity.HasComponent<MaterialComponent>()) {
            m_PreviewEntity.AddComponent<MaterialComponent>();
        }
        auto& matComp = m_PreviewEntity.GetComponent<MaterialComponent>();
        const auto& doc = m_Session.Document();
        if (m_ActivePreviewGeneration && m_ActivePreviewGeneration->Native) {
            // Private preview uses the synthetic path key + direct MaterialGraphReadyGeneration override;
            // it never queries or mutates the disk-backed CustomProgramCache entry for m_Session.FilePath().
            matComp.SetMaterialGraphAsset(UUID(doc.Identity), "__studio_private_preview__");
            const std::string& surf = m_ActivePreviewGeneration->Program.SurfaceType;
            matComp.SurfaceType = (surf == "Transparent") ? SurfaceType::Transparent
                                : (surf == "Additive") ? SurfaceType::Additive
                                : (surf == "Cutout" || surf == "AlphaCutout") ? SurfaceType::Cutout
                                : SurfaceType::Opaque;
            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450
                                : 2000;
            const std::string& cull = m_ActivePreviewGeneration->Program.CullMode;
            matComp.CullMode = (cull == "Front") ? CullMode::Front
                             : (cull == "None") ? CullMode::None
                             : CullMode::Back;
            matComp.DepthWrite = m_ActivePreviewGeneration->Program.DepthWrite;
            if (!m_PreviewInstances.empty()) {
                matComp.GraphInstance = m_PreviewInstances.front();
            } else {
                matComp.GraphInstance.Overrides.clear();
            }
        } else {
            matComp.SetAsset(0, nullptr);
            matComp.AlbedoColor = glm::vec4(0.45f, 0.45f, 0.48f, 1.0f);
            matComp.Roughness = 0.5f;
            matComp.Metallic = 0.0f;
            matComp.UseMaterialGraph = false;
            matComp.SyncToRHI();
        }
    }

    void MaterialGraphStudioPanel::SyncPreviewEnvironment() {
        if (!m_PreviewScene) return;
        auto& dstReg = m_PreviewScene->GetRegistry();

        auto ensureStudioLights = [&]() {
            if (!m_PreviewFillLight || !dstReg.valid(static_cast<entt::entity>(m_PreviewFillLight))) {
                m_PreviewFillLight = m_PreviewScene->CreateEntity("StudioPreviewFillLight");
                auto& flc = m_PreviewFillLight.AddComponent<DirectionalLightComponent>();
                flc.Azimuth = 0.0f;
                flc.Elevation = -90.0f;
                flc.Color = glm::vec3(0.7f);
                flc.Intensity = 1.0f;
                flc.AmbientIntensity = 0.65f;
                flc.CastShadows = false;
            }
            if (!m_PreviewLight || !dstReg.valid(static_cast<entt::entity>(m_PreviewLight))) {
                m_PreviewLight = m_PreviewScene->CreateEntity("StudioPreviewSunLight");
                auto& dlc = m_PreviewLight.AddComponent<DirectionalLightComponent>();
                dlc.Color = glm::vec3(1.0f);
                dlc.Intensity = 1.0f;
                dlc.AmbientIntensity = 0.65f;
                dlc.CastShadows = false;
            }
            if (m_PreviewLight && m_PreviewLight.HasComponent<DirectionalLightComponent>()) {
                auto& dlc = m_PreviewLight.GetComponent<DirectionalLightComponent>();
                dlc.Azimuth = m_PreviewSunAzimuth;
                dlc.Elevation = m_PreviewSunElevation;
            }
        };

        auto syncSkybox = [&]() {
            if (!m_PreviewUseHDRISkybox) {
                if (m_PreviewSky && dstReg.valid(static_cast<entt::entity>(m_PreviewSky))) {
                    m_PreviewScene->DestroyEntity(m_PreviewSky);
                }
                m_PreviewSky = {};
                return;
            }
            if (!m_PreviewSky || !dstReg.valid(static_cast<entt::entity>(m_PreviewSky))) {
                m_PreviewSky = m_PreviewScene->CreateEntity("StudioPreviewSkybox");
                m_PreviewSky.AddComponent<SkyboxComponent>();
            }
            auto& sb = m_PreviewSky.GetComponent<SkyboxComponent>();
            sb.Enabled = true;
            sb.EnvironmentLighting = true;
            sb.SyncWithSun = true;
            if (!m_PreviewHDRIPath.empty()) {
                std::string rel;
                if (!FileSystem::MakeAssetReference(m_PreviewHDRIPath, rel)) {
                    rel = PathToUtf8(m_PreviewHDRIPath);
                }
                sb.Type = SkyboxType::HDRCubemap;
                sb.HDRPath = std::move(rel);
            } else {
                sb.Type = SkyboxType::ProceduralAtmospheric;
                sb.HDRPath.clear();
            }
        };

        auto destroyStudioEnv = [&]() {
            if (m_PreviewLight && dstReg.valid(static_cast<entt::entity>(m_PreviewLight))) {
                m_PreviewScene->DestroyEntity(m_PreviewLight);
            }
            if (m_PreviewFillLight && dstReg.valid(static_cast<entt::entity>(m_PreviewFillLight))) {
                m_PreviewScene->DestroyEntity(m_PreviewFillLight);
            }
            if (m_PreviewSky && dstReg.valid(static_cast<entt::entity>(m_PreviewSky))) {
                m_PreviewScene->DestroyEntity(m_PreviewSky);
            }
            m_PreviewLight = {};
            m_PreviewFillLight = {};
            m_PreviewSky = {};
        };

        if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::Studio) {
            ClearMatchedSceneLighting();
            m_PreviewEnvironmentFallbackReason.clear();
            ensureStudioLights();
            syncSkybox();
            return;
        }

        std::vector<entt::entity> sourceEnvEntities;
        if (m_Scene && m_Scene->CanMutate()) {
            auto& srcReg = m_Scene->GetRegistry();
            auto maybeAdd = [&](entt::entity id) {
                if (std::find(sourceEnvEntities.begin(), sourceEnvEntities.end(), id) == sourceEnvEntities.end()) {
                    sourceEnvEntities.push_back(id);
                }
            };
            for (auto id : srcReg.view<DirectionalLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SkyboxComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<ReflectionProbeComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<VolumetricFogComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<DDGIProbeGridComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<PointLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SpotLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<RectLightComponent>()) maybeAdd(id);
        }

        if (sourceEnvEntities.empty()) {
            ClearMatchedSceneLighting();
            m_PreviewEnvironmentFallbackReason = m_Scene
                ? "Fallback: Studio lighting (active scene has no lights or skybox)"
                : "Fallback: Studio lighting (no active scene)";
            ensureStudioLights();
            syncSkybox();
            return;
        }

        m_PreviewEnvironmentFallbackReason.clear();
        destroyStudioEnv();

        auto& srcReg = m_Scene->GetRegistry();
        auto computeMatchID = [&](entt::entity srcEnt) -> uint64_t {
            const uint64_t base = srcReg.all_of<IDComponent>(srcEnt)
                ? static_cast<uint64_t>(srcReg.get<IDComponent>(srcEnt).ID)
                : static_cast<uint64_t>(entt::to_integral(srcEnt) + 1u);
            return base ? base : 1ULL;
        };

        std::unordered_map<uint64_t, Entity> existingByID;
        for (Entity prev : m_MatchedEnvEntities) {
            if (prev && dstReg.valid(static_cast<entt::entity>(prev))) {
                existingByID[static_cast<uint64_t>(prev.GetUUID())] = prev;
            }
        }

        std::vector<Entity> nextMatched;
        nextMatched.reserve(sourceEnvEntities.size());
        for (entt::entity srcEnt : sourceEnvEntities) {
            const uint64_t matchID = computeMatchID(srcEnt);
            Entity dstEnt;
            if (auto it = existingByID.find(matchID); it != existingByID.end()) {
                dstEnt = it->second;
                existingByID.erase(it);
            } else {
                const std::string tag = srcReg.all_of<TagComponent>(srcEnt)
                    ? srcReg.get<TagComponent>(srcEnt).Tag
                    : "MatchedStudioEnv";
                dstEnt = m_PreviewScene->CreateEntityWithUUID(UUID(matchID), tag);
            }

            if (dstEnt && dstEnt.HasComponent<TransformComponent>()) {
                const glm::mat4 worldMat = m_Scene->GetWorldTransform(srcEnt);
                const glm::vec3 axisX(worldMat[0]);
                const glm::vec3 axisY(worldMat[1]);
                const glm::vec3 axisZ(worldMat[2]);
                auto safeLen = [](const glm::vec3& v) {
                    const float len = glm::length(v);
                    return (std::isfinite(len) && len > 1e-5f) ? len : 1.0f;
                };
                const glm::vec3 scale(safeLen(axisX), safeLen(axisY), safeLen(axisZ));
                auto& dstTc = dstEnt.GetComponent<TransformComponent>();
                dstTc.Translation = glm::vec3(worldMat[3]);
                dstTc.Scale = scale;
                const glm::mat3 rotMat(axisX / scale.x, axisY / scale.y, axisZ / scale.z);
                dstTc.Rotation = glm::normalize(glm::quat_cast(rotMat));
            }

            auto syncComp = [&]<typename T>() {
                if (srcReg.all_of<T>(srcEnt)) {
                    if (dstEnt.HasComponent<T>()) dstEnt.GetComponent<T>() = srcReg.get<T>(srcEnt);
                    else dstEnt.AddComponent<T>(srcReg.get<T>(srcEnt));
                } else if (dstEnt.HasComponent<T>()) {
                    dstEnt.RemoveComponent<T>();
                }
            };
            syncComp.template operator()<DirectionalLightComponent>();
            syncComp.template operator()<SkyboxComponent>();
            syncComp.template operator()<ReflectionProbeComponent>();
            syncComp.template operator()<VolumetricFogComponent>();
            syncComp.template operator()<DDGIProbeGridComponent>();
            syncComp.template operator()<PointLightComponent>();
            syncComp.template operator()<SpotLightComponent>();
            syncComp.template operator()<RectLightComponent>();
            nextMatched.push_back(dstEnt);
        }
        for (const auto& [staleID, staleEnt] : existingByID) {
            (void)staleID;
            if (staleEnt && dstReg.valid(static_cast<entt::entity>(staleEnt))) {
                m_PreviewScene->DestroyEntity(staleEnt);
            }
        }
        m_MatchedEnvEntities = std::move(nextMatched);
        m_HasMatchedSceneLights = true;
    }

    namespace {
        bool DocumentRequestsSubsurface(const MaterialGraphDocument& doc) {
            if (doc.SurfaceType == "Transparent" || doc.SurfaceType == "Additive") return false;
            for (const auto& node : doc.Nodes) {
                if (node.Type != "PBRMasterOutput") continue;
                for (const auto& conn : doc.Connections) {
                    if (conn.To.NodeID == node.ID && conn.To.Pin == "SubsurfaceRadius") {
                        return true;
                    }
                }
                for (const auto& inp : node.Inputs) {
                    if (inp.Name != "SubsurfaceRadius") continue;
                    if (inp.Default && !inp.Default->Components.empty() && inp.Default->Components[0] > 0.0f) {
                        return true;
                    }
                }
            }
            return false;
        }
    }

    SceneRenderSettings MaterialGraphStudioPanel::BuildEffectivePreviewSettings(bool wantsSSS) const {
        SceneRenderSettings settings = (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings)
            ? m_SceneRenderSettings
            : SceneRenderSettings{};

        if (!m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings) {
            settings.EnableToneMapping = true;
            settings.EnableFXAA = true;
        }
        if (wantsSSS) {
            settings.EnableSubsurfaceScattering = true;
        }

        settings.ShowPhysicsDebug = false;
        settings.EnablePlanarReflections = false;
        settings.EnableStudioLightLobes = false;

        const bool usingMatchedScene = (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights);
        if (!usingMatchedScene) {
            bool hasSky = false;
            if (m_PreviewScene && m_PreviewUseHDRISkybox) {
                const auto& reg = m_PreviewScene->GetRegistry();
                for (auto id : reg.view<SkyboxComponent>()) {
                    if (reg.get<SkyboxComponent>(id).Enabled) { hasSky = true; break; }
                }
            }
            settings.EnableShadows = false;
            settings.EnableSkybox = hasSky;
            settings.EnableVolumetricFog = false;
            settings.EnableDDGI = false;
            settings.ClearColor = hasSky ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                                         : glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
        } else {
            bool hasSky = false, hasFog = false, hasDDGI = false;
            if (m_PreviewScene) {
                const auto& reg = m_PreviewScene->GetRegistry();
                for (auto id : reg.view<SkyboxComponent>()) {
                    if (reg.get<SkyboxComponent>(id).Enabled) { hasSky = true; break; }
                }
                for (auto id : reg.view<VolumetricFogComponent>()) {
                    if (reg.get<VolumetricFogComponent>(id).Enabled) { hasFog = true; break; }
                }
                for (auto id : reg.view<DDGIProbeGridComponent>()) {
                    if (reg.get<DDGIProbeGridComponent>(id).Enabled) { hasDDGI = true; break; }
                }
            }
            if (!m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings) {
                settings.EnableShadows = true;
                settings.EnableSkybox = hasSky;
                settings.EnableVolumetricFog = hasFog;
                settings.EnableDDGI = false;
            } else {
                settings.EnableSkybox = settings.EnableSkybox && hasSky;
                settings.EnableVolumetricFog = settings.EnableVolumetricFog && hasFog;
                settings.EnableDDGI = settings.EnableDDGI && hasDDGI;
            }
            settings.ClearColor = settings.EnableSkybox
                ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                : glm::vec4(0.06f, 0.07f, 0.09f, 1.0f);
        }

        const bool needsSingleSample = wantsSSS || IsPreviewBackdropActive();
        settings.MSAASamples = needsSingleSample ? 1u : 4u;
        if (!needsSingleSample && m_MatchSceneRenderPolicy && m_HasSceneRenderSettings) {
            settings.MSAASamples = m_SceneRenderSettings.MSAASamples;
        }
        return settings;
    }

    void MaterialGraphStudioPanel::RebuildPreviewScene() {
        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
        }
        ClearMatchedSceneLighting();
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewSky = {};
        m_PreviewScene->Clear();

        m_PreviewEntity = m_PreviewScene->CreateEntity("StudioPreviewMesh");
        auto& mc = m_PreviewEntity.AddComponent<MeshInstance3D>();
        switch (m_PreviewMeshType) {
            case PreviewMeshType::Cube:
                mc.AssetPath = "builtin://cube";
                mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                if (Window::HasActiveContext()) mc.VAO = PrimitiveMesh::CreateCube();
                break;
            case PreviewMeshType::Cylinder:
                mc.AssetPath = "builtin://cylinder";
                mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCylinder();
                if (Window::HasActiveContext()) mc.VAO = PrimitiveMesh::CreateCylinder(32);
                break;
            case PreviewMeshType::Plane:
                mc.AssetPath = "builtin://plane";
                mc.RHIMeshAsset = RHIMeshRegistry::Get().GetPlane();
                if (Window::HasActiveContext()) mc.VAO = PrimitiveMesh::CreatePlane(1, 1);
                break;
            case PreviewMeshType::Custom:
                if (!m_CustomMeshPath.empty()) {
                    mc.AssetPath = PathToUtf8(m_CustomMeshPath);
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(mc.AssetPath);
                    mc.VAO = m_CustomMeshVAO;
                    break;
                }
                [[fallthrough]];
            case PreviewMeshType::Sphere:
            default:
                mc.AssetPath = "builtin://sphere";
                mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                if (Window::HasActiveContext()) {
                    mc.VAO = (m_SerializerContext && m_SerializerContext->SphereMesh)
                        ? m_SerializerContext->SphereMesh
                        : PrimitiveMesh::CreateSphere(64, 96);
                }
                break;
        }

        SyncPreviewMaterialComponent();

        m_BuiltPreviewBackdrop = IsPreviewBackdropActive();
        if (m_BuiltPreviewBackdrop) {
            auto addBackdrop = [&](const char* name, glm::vec3 position, glm::vec3 size, float luminance) {
                auto part = m_PreviewScene->CreateEntity(name);
                auto& transform = part.GetComponent<TransformComponent>();
                transform.Translation = position;
                transform.Scale = size;
                part.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                auto& material = part.AddComponent<MaterialComponent>();
                material.AlbedoColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                material.EnableSpecularHighlights = false;
                material.EmissionColor = glm::vec3(luminance);
                material.EmissionIntensity = 1.0f;
            };
            addBackdrop("Refraction backdrop", {0.0f, 0.0f, -4.5f}, {32.0f, 10.0f, 0.1f}, 0.14f);
            for (int stripe = -4; stripe <= 4; ++stripe) {
                addBackdrop("Refraction stripe", {stripe * 0.8f, 0.0f, -4.4f}, {0.36f, 10.0f, 0.04f}, 0.7f);
            }
        }

        SyncPreviewEnvironment();
        m_PreviewSceneDirty = false;
    }

    static bool ConfigureHeadlessPreviewTargets(
        std::shared_ptr<RHI::RHIViewTargets>& targets,
        uint32_t width,
        uint32_t height,
        const SceneRenderSettings& settings,
        bool wantsSSS,
        const RenderVolumetricFog* authoredFog,
        const RenderDDGIProbeGrid* authoredDDGI) {
        const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
            .ResolveSettings(settings);
        const RenderVolumetricFog* activeFog = (resolved.EnableVolumetricFog && authoredFog && authoredFog->Enabled)
            ? authoredFog : nullptr;
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, activeFog);
        ViewTargetContract::ViewTargetPolicyInput targetInput;
        targetInput.Width = width;
        targetInput.Height = height;
        targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        targetInput.EnableDepth = true;
        targetInput.OwnPrimary = true;
        targetInput.IsSubCapture = false;
        targetInput.WantsSubsurface = wantsSSS;
        targetInput.VolumetricFog = activeFog;
        targetInput.DDGIProbeGrid = (effective.EnableDDGI && authoredDDGI && authoredDDGI->Enabled)
            ? authoredDDGI : nullptr;
        const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
        if (!targets || !targets->IsValid() || targets->GetDesc() != targetDesc) {
            auto candidate = std::make_shared<RHI::RHIViewTargets>();
            if (!candidate->Configure(targetDesc)) {
                return false;
            }
            targets = std::move(candidate);
        }
        return true;
    }

    void MaterialGraphStudioPanel::EnsurePreviewResources(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(1u, width);
        m_PreviewHeight = std::max(1u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_PreviewRHIViewport) {
                    InitRHI(m_ImGuiLayer);
                } else if (m_PreviewRHIViewport->GetWidth() != m_PreviewWidth ||
                           m_PreviewRHIViewport->GetHeight() != m_PreviewHeight) {
                    m_PreviewRHIViewport->Resize(m_PreviewWidth, m_PreviewHeight);
                }
            } else {
                const auto settings = BuildEffectivePreviewSettings(false);
                const auto authoredFog = m_PreviewScene ? Axle::ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
                const auto authoredDDGI = m_PreviewScene ? Axle::ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
                ConfigureHeadlessPreviewTargets(
                    m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings, false,
                    authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr);
            }
        } else if (Window::HasActiveContext()) {
            if (!m_PreviewFramebuffer ||
                m_PreviewFramebuffer->GetSpecification().Width != m_PreviewWidth ||
                m_PreviewFramebuffer->GetSpecification().Height != m_PreviewHeight) {
                FramebufferSpecification spec;
                spec.Width = m_PreviewWidth;
                spec.Height = m_PreviewHeight;
                m_PreviewFramebuffer = Framebuffer::Create(spec);
            }
        }
    }

    bool MaterialGraphStudioPanel::RenderPreviewToTarget() {
        if (m_PreviewSceneDirty || !m_PreviewScene || m_BuiltPreviewBackdrop != IsPreviewBackdropActive()) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) return false;

        SyncPreviewMaterialComponent();
        SyncPreviewEnvironment();

        if (m_PreviewEntity && m_PreviewEntity.HasComponent<TransformComponent>()) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            const glm::mat4 obj = GetPreviewObjectTransform();
            tc.Translation = glm::vec3(obj[3]);
            const glm::vec3 sx(glm::length(glm::vec3(obj[0])),
                               glm::length(glm::vec3(obj[1])),
                               glm::length(glm::vec3(obj[2])));
            tc.Scale = sx;
            const glm::mat3 rot(glm::vec3(obj[0]) / sx.x, glm::vec3(obj[1]) / sx.y, glm::vec3(obj[2]) / sx.z);
            tc.Rotation = glm::normalize(glm::quat_cast(rot));
        }

        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera camera = BuildPreviewCamera(aspect);

        const bool graphWantsSSS = DocumentRequestsSubsurface(m_Session.Document());
        SceneRenderSettings settings = BuildEffectivePreviewSettings(false);
        if (graphWantsSSS) settings.EnableSubsurfaceScattering = true;
        const uint32_t probeSamples = (graphWantsSSS || !m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings)
            ? 1u
            : settings.MSAASamples;
        const bool wantsSSS = graphWantsSSS ||
            (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings && !settings.EnableSubsurfaceScattering
                ? false
                : Axle::SceneRequiresSubsurfacePass(*m_PreviewScene, settings, probeSamples));
        settings = BuildEffectivePreviewSettings(wantsSSS);
        m_LastEffectivePreviewSettings = settings;

        const auto authoredFog = Axle::ExtractVolumetricFog(*m_PreviewScene);
        const auto authoredDDGI = Axle::ExtractDDGIProbeGrid(*m_PreviewScene);

        EnsurePreviewResources(m_PreviewWidth, m_PreviewHeight);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_PreviewWidth;
        request.Height = m_PreviewHeight;
        request.Camera = camera;
        request.CameraCut = m_PreviewHistoryReset;
        request.DeltaTime = ImGui::GetCurrentContext() ? std::max(1e-4f, ImGui::GetIO().DeltaTime) : (1.0f / 60.0f);
        request.Settings = settings;
        request.Name = "MaterialGraphStudioPreview";
        if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights && m_Scene) {
            const auto lifetime = m_Scene->GetLifetime();
            request.ReflectionCaptureSource = RenderWorld::SceneIdentity{
                m_Scene->GetInstanceId(), lifetime ? lifetime->Epoch.load(std::memory_order_relaxed) : 0};
        }

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
                if (!m_PreviewRHIViewport->SetRenderOptions(
                        settings, authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr, wantsSSS)) {
                    m_PreviewDiagnostic = "Studio preview target reconfiguration failed";
                    return false;
                }
                request.ColorTarget = m_PreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_PreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_PreviewRHIViewport->GetTargets();
            } else if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
                if (!ConfigureHeadlessPreviewTargets(
                        m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings, wantsSSS,
                        authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr)) {
                    m_PreviewDiagnostic = "Studio headless preview target reconfiguration failed";
                    return false;
                }
                request.ColorTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_HeadlessPreviewTargets;
            } else {
                m_PreviewDiagnostic = "Studio preview RHI target unavailable";
                return false;
            }
        } else if (m_PreviewFramebuffer) {
            request.GLTargetFBO = m_PreviewFramebuffer;
        } else {
            m_PreviewDiagnostic = "No GPU rendering context available";
            return false;
        }

        m_LastPreviewResult = RenderService::Get().RenderView(*m_PreviewScene, request, m_ActivePreviewGeneration);
        m_PreviewDiagnostic = m_LastPreviewResult.ErrorMessage;
        if (m_LastPreviewResult.Success) {
            m_PreviewHistoryReset = false;
            StampPreviewCompletionToken(m_LastPreviewResult.CompletionToken);
        }
        return m_LastPreviewResult.Success;
    }

    void MaterialGraphStudioPanel::RenderFloatingPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax) {
        const float canvasW = std::max(1.0f, canvasMax.x - canvasMin.x);
        const float canvasH = std::max(1.0f, canvasMax.y - canvasMin.y);
        const float margin = 10.0f;
        const float maxAllowedW = std::max(140.0f, canvasW - margin * 2.0f);
        const float maxAllowedH = std::max(34.0f, canvasH - margin * 2.0f);

        const ImVec2 targetSize = m_PreviewCollapsed
            ? ImVec2(std::min(220.0f, maxAllowedW), std::min(34.0f, maxAllowedH))
            : ImVec2(std::min(288.0f, maxAllowedW), std::min(342.0f, maxAllowedH));
        const ImVec2 overlayPos(std::max(canvasMin.x + margin, canvasMax.x - margin - targetSize.x),
                                std::max(canvasMin.y + margin, canvasMax.y - margin - targetSize.y));

        ImGui::SetCursorScreenPos(overlayPos);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.12f, 0.15f, 0.94f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f, 6.0f));
        if (ImGui::BeginChild("##MGStudioPreviewOverlay", targetSize, ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("3D Preview");
            ImGui::SameLine();
            if (m_IsCompiling) {
                ImGui::TextColored(ImVec4(0.45f, 0.78f, 0.98f, 1.0f), "[Rev %llu...]",
                                   static_cast<unsigned long long>(m_PendingCompileRevision));
            } else if (m_ActivePreviewGeneration) {
                ImGui::TextColored(m_LastFailedRevision ? ImVec4(0.96f, 0.62f, 0.34f, 1.0f) : ImVec4(0.46f, 0.86f, 0.56f, 1.0f),
                                   "[Rev %llu]", static_cast<unsigned long long>(m_ActivePreviewRevision));
            } else {
                ImGui::TextDisabled("[Idle]");
            }
            const float btnW = 24.0f;
            ImGui::SameLine(std::max(100.0f, ImGui::GetWindowContentRegionMax().x - btnW));
            if (ImGui::Button(m_PreviewCollapsed ? "+##MGPvToggle" : "-##MGPvToggle", ImVec2(btnW, 0.0f))) {
                m_PreviewCollapsed = !m_PreviewCollapsed;
            }

            if (!m_PreviewCollapsed) {
                const char* meshNames[] = {"Sphere", "Cube", "Cylinder", "Plane", "Custom"};
                int meshIdx = static_cast<int>(m_PreviewMeshType);
                ImGui::SetNextItemWidth(92.0f);
                if (ImGui::Combo("##MGPvMesh", &meshIdx, meshNames, 5)) {
                    const auto nextMesh = static_cast<PreviewMeshType>(meshIdx);
                    if (nextMesh == PreviewMeshType::Custom && m_CustomMeshPath.empty()) {
                        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                        const std::string picked = FileDialogs::OpenFile("3D Mesh (*.axlemesh;*.obj;*.glb;*.gltf)\0*.axlemesh;*.obj;*.glb;*.gltf\0", root.c_str());
                        if (!picked.empty()) {
                            LoadCustomPreviewMesh(PathFromUtf8(picked));
                        }
                    } else {
                        SetPreviewMeshType(nextMesh);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("...##MGPvMeshPick", ImVec2(24.0f, 0.0f))) {
                    const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                    const std::string picked = FileDialogs::OpenFile("3D Mesh (*.axlemesh;*.obj;*.glb;*.gltf)\0*.axlemesh;*.obj;*.glb;*.gltf\0", root.c_str());
                    if (!picked.empty()) {
                        LoadCustomPreviewMesh(PathFromUtf8(picked));
                    }
                }
                ImGui::SameLine();
                const char* envNames[] = {"Studio", "Sky IBL", "HDRI", "Match Scene"};
                int envIdx = 0;
                if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene) envIdx = 3;
                else if (m_PreviewUseHDRISkybox && !m_PreviewHDRIPath.empty()) envIdx = 2;
                else if (m_PreviewUseHDRISkybox) envIdx = 1;
                ImGui::SetNextItemWidth(std::max(72.0f, ImGui::GetContentRegionAvail().x - 28.0f));
                if (ImGui::Combo("##MGPvEnv", &envIdx, envNames, 4)) {
                    if (envIdx == 3) {
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::MatchScene);
                    } else if (envIdx == 2) {
                        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                        const std::string picked = FileDialogs::OpenFile("HDR Environment (*.hdr;*.exr)\0*.hdr;*.exr\0", root.c_str());
                        if (!picked.empty()) {
                            SetPreviewHDRIPath(PathFromUtf8(picked));
                        } else {
                            SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                            SetPreviewUseHDRISkybox(true);
                        }
                    } else if (envIdx == 1) {
                        m_PreviewHDRIPath.clear();
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                        SetPreviewUseHDRISkybox(true);
                    } else {
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                        SetPreviewUseHDRISkybox(false);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("R##MGPvReset", ImVec2(22.0f, 0.0f))) {
                    ResetPreviewCamera();
                }

                bool backdrop = IsPreviewBackdropActive();
                if (ImGui::Checkbox("Backdrop##MGPvBackdrop", &backdrop)) {
                    SetPreviewBackdropOverride(backdrop);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto##MGPvAuto", &m_PreviewTurntable);

                if (m_PreviewTurntable && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    m_PreviewObjectYaw += ImGui::GetIO().DeltaTime * 30.0f;
                    if (m_PreviewObjectYaw > 360.0f) m_PreviewObjectYaw -= 360.0f;
                }

                const float footerH = 18.0f;
                const ImVec2 availVP = ImGui::GetContentRegionAvail();
                const float vpW = std::max(64.0f, availVP.x);
                const float vpH = std::max(80.0f, availVP.y - footerH - 4.0f);
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 p1(p0.x + vpW, p0.y + vpH);
                ImDrawList* drawList = ImGui::GetWindowDrawList();

                const float tile = 16.0f;
                for (float y = p0.y; y < p1.y; y += tile) {
                    for (float x = p0.x; x < p1.x; x += tile) {
                        const int cx = static_cast<int>((x - p0.x) / tile);
                        const int cy = static_cast<int>((y - p0.y) / tile);
                        const ImU32 col = ((cx + cy) % 2 == 0) ? IM_COL32(118, 118, 118, 255) : IM_COL32(64, 64, 64, 255);
                        drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + tile, p1.x), std::min(y + tile, p1.y)), col);
                    }
                }

                SetPreviewSize(static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH));
                const bool rendered = (RenderService::Get().IsInitialized() && RenderPreviewToTarget());
                if (rendered && RHI::RHIDevice::Get().IsNativeReady() &&
                    m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid() &&
                    m_PreviewRHIViewport->GetImTextureID() != 0) {
                    const glm::vec2 uv0 = m_PreviewRHIViewport->GetUV0();
                    const glm::vec2 uv1 = m_PreviewRHIViewport->GetUV1();
                    drawList->AddImage(
                        static_cast<ImTextureID>(m_PreviewRHIViewport->GetImTextureID()),
                        p0, p1, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                } else if (rendered && !RHI::RHIDevice::Get().IsNativeReady() && m_PreviewFramebuffer) {
                    const u32 texID = m_PreviewFramebuffer->GetColorAttachmentRendererID();
                    if (m_DeferredRelease) m_DeferredRelease([owner = m_PreviewFramebuffer] {});
                    drawList->AddImage(
                        static_cast<ImTextureID>(texID),
                        p0, p1, ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
                } else {
                    const char* msg = RHI::RHIDevice::Get().IsNativeReady() ? "Preview initializing..." : "GPU Preview unavailable";
                    const ImVec2 sz = ImGui::CalcTextSize(msg);
                    drawList->AddText(ImVec2(p0.x + (vpW - sz.x) * 0.5f, p0.y + (vpH - sz.y) * 0.5f),
                                      IM_COL32(215, 220, 228, 255), msg);
                }

                ImGui::SetCursorScreenPos(p0);
                ImGui::InvisibleButton("##MGPreviewSurface", ImVec2(vpW, vpH),
                                       ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonMiddle |
                                       ImGuiButtonFlags_MouseButtonRight);
                const bool hovered = ImGui::IsItemHovered();
                const bool active = ImGui::IsItemActive();
                if (hovered) {
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (wheel != 0.0f) {
                        m_PreviewZoom = std::clamp(m_PreviewZoom - wheel * 0.12f, 0.25f, 4.0f);
                    }
                }
                if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                    const ImVec2 delta = ImGui::GetIO().MouseDelta;
                    m_PreviewObjectYaw += delta.x * 0.75f;
                    m_PreviewObjectPitch = std::clamp(m_PreviewObjectPitch + delta.y * 0.75f, -85.0f, 85.0f);
                }
                if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                    const ImVec2 delta = ImGui::GetIO().MouseDelta;
                    const float cy = glm::radians(m_PreviewYaw);
                    const float cp = glm::radians(m_PreviewPitch);
                    const glm::vec3 right(std::cos(cy), 0.0f, -std::sin(cy));
                    const glm::vec3 up(-std::sin(cp) * std::sin(cy), std::cos(cp), -std::sin(cp) * std::cos(cy));
                    m_PreviewPanOffset += (right * delta.x - up * delta.y) * 0.005f * m_PreviewMaxDim;
                }

                const std::string& statusNote = !m_PreviewEnvironmentFallbackReason.empty()
                    ? m_PreviewEnvironmentFallbackReason
                    : m_PreviewDiagnostic;
                if (!statusNote.empty()) {
                    ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.35f, 1.0f), "%s", statusNote.c_str());
                } else {
                    ImGui::TextDisabled("%s | %s%s",
                                        meshNames[std::clamp(static_cast<int>(m_PreviewMeshType), 0, 4)],
                                        envNames[envIdx],
                                        backdrop ? " | Backdrop" : "");
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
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

}
