#include <Kite/Path.hpp>
#include <Kite/VFXStudioPanel.hpp>
#include <Kite/CurveEditorWidget.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderCommand.hpp>
#include <Kite/Window.hpp>
#include <Kite/Shader.hpp>
#include <Kite/Texture2D.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Scene.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/ShaderDragDropDecoder.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <imgui.h>
#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <iostream>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <thread>
#include <unordered_map>

namespace Kite {

    static const char* s_GridVertSrc = R"(
        #version 450 core
        layout(location = 0) in vec3 a_Position;
        layout(location = 1) in vec4 a_Color;

        uniform mat4 u_ViewProjection;
        out vec4 v_Color;

        void main() {
            v_Color = a_Color;
            gl_Position = u_ViewProjection * vec4(a_Position, 1.0);
        }
    )";

    static const char* s_GridFragSrc = R"(
        #version 450 core
        in vec4 v_Color;
        layout(location = 0) out vec4 o_Color;

        void main() {
            o_Color = v_Color;
        }
    )";

    namespace {
        std::atomic<uint64_t> s_NextVfxCompileSessionId{1ull};
    }

    VFXStudioPanel::VFXStudioPanel()
        : m_CompileSessionID(s_NextVfxCompileSessionId.fetch_add(1ull, std::memory_order_relaxed)) {
        m_Config = ParticleEmitterConfig::CreateNeutral();
        SyncStacksFromDocument();
        m_Transport.NotifyExternalReset(m_IsPlaying ? VFXPlaybackState::Playing : VFXPlaybackState::Stopped);
        const auto path = PathToUtf8(FileSystem::GetAssetDirectory() / "VFX" / "NewEffect.kiteasset");
        strncpy_s(m_FilePath, path.c_str(), sizeof(m_FilePath) - 1);

        if (Window::HasActiveContext()) {
            FramebufferSpecification spec;
            spec.Width = m_ViewportWidth;
            spec.Height = m_ViewportHeight;
            m_Framebuffer = Framebuffer::Create(spec);

            m_ParticleRenderer = std::make_unique<ParticleRenderer>();
            InitGridShader();
        }
    }

    VFXStudioPanel::~VFXStudioPanel() {
        m_CompileQueue.CancelSession(m_CompileSessionID);
        m_CompileQueue.Shutdown();
        ShutdownRHI();
        if (Window::HasActiveContext()) {
            if (glad_glDeleteVertexArrays && m_GridVAO) {
                glDeleteVertexArrays(1, &m_GridVAO);
                m_GridVAO = 0;
            }
            if (glad_glDeleteBuffers && m_GridVBO) {
                glDeleteBuffers(1, &m_GridVBO);
                m_GridVBO = 0;
            }
        }
    }

    void VFXStudioPanel::Shutdown() {
        m_CompileQueue.CancelSession(m_CompileSessionID);
        m_CompileQueue.Shutdown();
        m_GenerationStore.Clear();
        SetSceneContext(nullptr);
        ShutdownRHI();
    }

    void VFXStudioPanel::ShutdownRHI() {
        m_PreviewGrid.clear();
        m_PreviewEntity = {};
        m_PreviewScene.reset();
        m_RHIViewport.reset();
        m_ImGuiLayer = nullptr;
    }

    void VFXStudioPanel::InitRHI(ImGuiLayer* imguiLayer) {
        m_ImGuiLayer = imguiLayer;
        m_DeferredRelease=imguiLayer?imguiLayer->GetDeferredReleaser():GuiDeferredReleaser{};
        if (!m_ImGuiLayer) return;

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport) {
                m_RHIViewport = std::make_unique<RHIViewportDescriptor>();
            }
            m_RHIViewport->Init(m_ImGuiLayer, m_ViewportWidth, m_ViewportHeight, RHI::RHITextureFormat::RGBA8_UNORM, true);

        }
    }

    void VFXStudioPanel::InitGridShader() {
        if (!glad_glGenVertexArrays || !glad_glGenBuffers || !glad_glBindVertexArray || !glad_glBindBuffer || !glad_glBufferData) return;

        m_GridShader = std::make_unique<Shader>(s_GridVertSrc, s_GridFragSrc);

        std::vector<float> gridVertices;
        const int gridLines = 20;
        const float spacing = 0.5f;
        const float extent = (gridLines * spacing) * 0.5f;

        for (int i = 0; i <= gridLines; ++i) {
            float coord = -extent + i * spacing;

            glm::vec4 colorZ = (i == gridLines / 2) ? glm::vec4(0.2f, 0.4f, 0.9f, 0.8f) : glm::vec4(0.25f, 0.28f, 0.35f, 0.4f);
            gridVertices.insert(gridVertices.end(), { -extent, 0.0f, coord, colorZ.r, colorZ.g, colorZ.b, colorZ.a });
            gridVertices.insert(gridVertices.end(), {  extent, 0.0f, coord, colorZ.r, colorZ.g, colorZ.b, colorZ.a });

            glm::vec4 colorX = (i == gridLines / 2) ? glm::vec4(0.9f, 0.2f, 0.3f, 0.8f) : glm::vec4(0.25f, 0.28f, 0.35f, 0.4f);
            gridVertices.insert(gridVertices.end(), { coord, 0.0f, -extent, colorX.r, colorX.g, colorX.b, colorX.a });
            gridVertices.insert(gridVertices.end(), { coord, 0.0f,  extent, colorX.r, colorX.g, colorX.b, colorX.a });
        }

        glGenVertexArrays(1, &m_GridVAO);
        glBindVertexArray(m_GridVAO);

        glGenBuffers(1, &m_GridVBO);
        glBindBuffer(GL_ARRAY_BUFFER, m_GridVBO);
        glBufferData(GL_ARRAY_BUFFER, gridVertices.size() * sizeof(float), gridVertices.data(), GL_STATIC_DRAW);

        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)0);

        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(3 * sizeof(float)));

        glBindVertexArray(0);
    }

    void VFXStudioPanel::SyncStacksFromDocument() {
        const auto& def = m_Document.GetDefinition();
        const auto selectedId = m_Document.GetSelectedEmitterId();
        m_EmitterStacks.clear();
        m_SelectedStackIndex = 0;
        const bool nativeGpu = RHI::RHIDevice::Get().IsNativeReady();
        for (size_t i = 0; i < def.Emitters.size(); ++i) {
            const auto& emitter = def.Emitters[i];
            if (emitter.Id == selectedId)
                m_SelectedStackIndex = m_EmitterStacks.size();
            m_EmitterStacks.emplace_back();
            auto& st = m_EmitterStacks.back();
            st.SetDefinition(emitter);
            VFXRouteContext rCtx{};
            rCtx.GpuSimulationAvailable = nativeGpu;
            rCtx.AllowAutoToGpu = false;
            const VFXRouteResolution rRes = VFXRoutePolicy::ResolveEmitter(emitter, &def, rCtx);
            st.ResolvedRoute = rRes.ResolvedRoute;
            if (st.ResolvedRoute == VFXExecutionRoute::GPU) {
                st.GpuPoolKey = (0x57D1000000000000ull ^ ((m_CompileSessionID & 0xFFFFull) << 32u)) |
                                static_cast<uint64_t>(i + 1u);
                st.GpuPoolCapacity = VFXRoutePolicy::ComputeGpuPoolCapacity(st.Config.MaxParticles);
                st.GpuResetPending = true;
                st.GpuLogicalTickID = 1ull;
                if (st.VisualGraph.HasCustomExpressions()) {
                    VFXCompiledEmitterIR ir;
                    std::vector<VFXGraphDiagnostic> irDiags;
                    if (VFXEffectCompiler::CompileEmitter(def, emitter, def.ComputeSemanticHash(), ir, irDiags) &&
                        ir.Valid && ir.UsesCustomShader) {
                        st.GpuCustomShaderKey = ir.StructuralHash;
                    }
                }
            }
        }
        m_Config = m_EmitterStacks.empty() ? ParticleEmitterConfig::CreateNeutral()
                                          : m_EmitterStacks[m_SelectedStackIndex].Config;
        ResetPreview();
        ScheduleGraphCompileIfSemanticChanged();
    }

    void VFXStudioPanel::SyncDocumentFromStacks() {
        auto definition = m_Document.GetDefinition();
        definition.Emitters.clear();
        for (const auto &stack : m_EmitterStacks)
            definition.Emitters.push_back(stack.GetDefinition());
        m_Document.ReplaceDefinition(definition);
    }

    void VFXStudioPanel::NewDocument(const std::string& name) {
        FinishEmitterEdit();
        if (m_Document.IsDirty() && !m_DiscardApproved) {
            m_PendingAction = 1;
            m_PendingPath = name;
            return;
        }
        m_DiscardApproved = false;
        m_LastCompiledSemanticHash = 0ull;
        m_GraphNeedsFrameAll = true;
        m_Document.NewEffect(name);
        m_AssetDocumentMode = true;
        SyncStacksFromDocument();
    }
    bool VFXStudioPanel::OpenDocument(const std::string& filePath) {
        FinishEmitterEdit();
        if (m_Document.IsDirty() && !m_DiscardApproved) {
            m_PendingAction = 2;
            m_PendingPath = filePath;
            return false;
        }
        m_DiscardApproved = false;
        m_Diagnostics.clear();
        m_LastCompiledSemanticHash = 0ull;
        m_GraphNeedsFrameAll = true;
        if (!m_Document.OpenEffect(filePath, m_Diagnostics))
            return false;
        m_AssetDocumentMode = true;
        SyncStacksFromDocument();
        return true;
    }
    std::optional<std::filesystem::path> VFXStudioPanel::GetCurrentPath() const {
        const auto& pathStr = m_Document.GetFilePath();
        if (pathStr.empty()) {
            return std::nullopt;
        }
        return PathFromUtf8(pathStr);
    }

    std::string VFXStudioPanel::GetWorkspaceTitle() const {
        if (!m_Document.GetFilePath().empty()) {
            const auto stem = PathFromUtf8(m_Document.GetFilePath()).stem();
            if (!stem.empty()) {
                return PathToUtf8(stem);
            }
        }
        const auto& name = m_Document.GetDefinition().Name;
        return name.empty() ? std::string("Untitled VFX") : name;
    }

    bool VFXStudioPanel::SaveDocument(std::string* outError) {
        SyncCurrentStackConfig();
        m_Document.CommitTransaction("Edit Emitter Modules");
        m_Diagnostics.clear();
        const bool ok = m_Document.Save(m_Diagnostics);
        if (ok) {
            if (!m_Document.GetFilePath().empty()) {
                strncpy_s(m_FilePath, m_Document.GetFilePath().c_str(), sizeof(m_FilePath) - 1);
            }
            if (m_OnPublishedCallback && !m_Document.GetFilePath().empty()) {
                m_OnPublishedCallback(PathFromUtf8(m_Document.GetFilePath()));
            }
        } else if (outError) {
            *outError = CollectDiagnosticsSummary();
        }
        return ok;
    }

    void VFXStudioPanel::RelocateCleanDocument(const std::filesystem::path& path) {
        if (m_Document.IsDirty()) return;
        const auto text = PathToUtf8(path);
        m_Document.RelocateCleanDocument(text);
        strncpy_s(m_FilePath, text.c_str(), sizeof(m_FilePath) - 1);
    }

    void VFXStudioPanel::DiscardDocument() {
        m_Document.DiscardChanges();
        SyncStacksFromDocument();
    }

    bool VFXStudioPanel::DiscardChanges(std::string* outError) {
        if (m_Document.GetFilePath().empty()) {
            DiscardDocument();
            return true;
        }
        m_Diagnostics.clear();
        const bool ok = m_Document.OpenEffect(m_Document.GetFilePath(), m_Diagnostics);
        if (ok) {
            SyncStacksFromDocument();
            return true;
        }
        if (outError) {
            *outError = CollectDiagnosticsSummary();
        }
        return false;
    }

    bool VFXStudioPanel::SaveDocumentAs(const std::string& filePath, std::string* outError) {
        SyncCurrentStackConfig();
        m_Document.CommitTransaction("Edit Emitter Modules");
        m_Diagnostics.clear();
        const bool ok = m_Document.SaveAs(filePath, m_Diagnostics);
        if (ok) {
            strncpy_s(m_FilePath, filePath.c_str(), sizeof(m_FilePath) - 1);
            if (m_OnPublishedCallback && !filePath.empty()) {
                m_OnPublishedCallback(PathFromUtf8(filePath));
            }
        } else if (outError) {
            *outError = CollectDiagnosticsSummary();
        }
        return ok;
    }

    bool VFXStudioPanel::SaveDocumentAs(const std::filesystem::path& filePath, std::string* outError) {
        return SaveDocumentAs(PathToUtf8(filePath), outError);
    }
    VFXRuntimeEmitterStack* VFXStudioPanel::GetCurrentEmitterStack() {
        return m_SelectedStackIndex < m_EmitterStacks.size() ? &m_EmitterStacks[m_SelectedStackIndex]
                                                             : nullptr;
    }
    void VFXStudioPanel::SelectEmitterStack(size_t index) {
        if (index >= m_EmitterStacks.size())
            return;
        FinishEmitterEdit();
        m_SelectedStackIndex = index;
        m_Config = m_EmitterStacks[index].Config;
        m_Document.SelectEmitter(m_EmitterStacks[index].Id);
    }
    void VFXStudioPanel::AddEmitterStack(const std::string& name, const ParticleEmitterConfig& config) {
        FinishEmitterEdit();
        m_Document.AddEmitter(name, config);
        SyncStacksFromDocument();
    }
    void VFXStudioPanel::RemoveEmitterStack(size_t index) {
        if (index >= m_EmitterStacks.size())
            return;
        FinishEmitterEdit();
        m_Diagnostics.clear();
        if (m_Document.RemoveEmitter(m_EmitterStacks[index].Id, m_Diagnostics))
            SyncStacksFromDocument();
    }
    void VFXStudioPanel::FinishEmitterEdit() {
        SyncCurrentStackConfig();
        m_Document.CommitTransaction("Edit Emitter Modules");
    }

    bool VFXStudioPanel::DuplicateEmitterStack(size_t index) {
        if (index >= m_EmitterStacks.size()) return false;
        FinishEmitterEdit();
        if (m_Document.DuplicateEmitter(m_EmitterStacks[index].Id).empty()) return false;
        SyncStacksFromDocument();
        return true;
    }

    bool VFXStudioPanel::ReorderEmitterStack(size_t from, size_t to) {
        FinishEmitterEdit();
        if (!m_Document.ReorderEmitter(from, to)) return false;
        SyncStacksFromDocument();
        return true;
    }

    bool VFXStudioPanel::SetSubEmitterTarget(size_t linkIndex, const std::string& targetId) {
        auto* stack = GetCurrentEmitterStack();
        if (!stack || linkIndex > m_Config.SubEmitters.size()) return false;
        auto candidate = m_Config;
        if (linkIndex == candidate.SubEmitters.size())
            candidate.SubEmitters.emplace_back(SubEmitterTrigger::Collision, targetId, 1, 1.0f);
        else candidate.SubEmitters[linkIndex].TargetEmitterName = targetId;
        auto effect = m_Document.GetDefinition();
        auto* emitter = effect.FindEmitter(stack->Id);
        if (!emitter) return false;
        emitter->Config = candidate;
        std::vector<std::string> errors;
        m_Diagnostics.clear();
        if (!effect.HasEmitter(targetId) || !ValidateSubEmitterGraph(effect, errors)) {
            for (const auto& error : errors)
                m_Diagnostics.push_back({VFXDiagnosticSeverity::Error, "INVALID_SUB_EMITTER", stack->Id, error});
            if (m_Diagnostics.empty()) m_Diagnostics.push_back({VFXDiagnosticSeverity::Error,
                "INVALID_SUB_EMITTER", stack->Id, "Choose an existing emitter in this effect."});
            return false;
        }
        m_Config = std::move(candidate);
        SyncCurrentStackConfig();
        return true;
    }

    bool VFXStudioPanel::ApplyToSelectedEntity() {
        if (!m_SelectedEntity || !m_SelectedEntity.HasComponent<VFXComponent>()) return false;
        FinishEmitterEdit();
        std::vector<std::string> errors;
        if (!ValidateParticleEffectDefinition(m_Document.GetDefinition(), errors)) {
            m_Diagnostics.clear();
            for (const auto& error : errors) m_Diagnostics.push_back({VFXDiagnosticSeverity::Error, "INVALID_EFFECT", "", error});
            return false;
        }
        auto& component = m_SelectedEntity.GetComponent<VFXComponent>();
        component.SetInlineDefinition(m_Document.GetDefinition());
        if (m_Scene) {
            m_Scene->GetVFXSystem().RebuildInstance(*m_Scene, static_cast<entt::entity>(m_SelectedEntity), m_PhysicsScene);
        }
        return true;
    }

    Entity VFXStudioPanel::CreateSceneInstance(const glm::vec3& position) {
        if (!m_Scene || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return {};
        FinishEmitterEdit();
        std::vector<std::string> errors;
        if (!ValidateParticleEffectDefinition(m_Document.GetDefinition(), errors)) {
            m_Diagnostics.clear();
            for (const auto& error : errors) m_Diagnostics.push_back({VFXDiagnosticSeverity::Error, "INVALID_EFFECT", "", error});
            return {};
        }
        auto entity = m_Scene->CreateEntity(m_Document.GetDefinition().Name);
        entity.GetComponent<TransformComponent>().Translation = position;
        auto& component = entity.AddComponent<VFXComponent>();
        if (!m_Document.IsDirty() && !m_Document.GetFilePath().empty()) {
            component.SetReference(UUID(m_Document.GetIdentityUUID()), m_Document.GetFilePath());
        } else {
            component.SetInlineDefinition(m_Document.GetDefinition());
        }
        m_Scene->GetVFXSystem().RebuildInstance(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
        m_SelectedEntity = entity;
        return entity;
    }

    bool VFXStudioPanel::GetPreviewBounds(glm::vec3& minimum, glm::vec3& maximum) const {
        minimum = glm::vec3(std::numeric_limits<float>::max());
        maximum = glm::vec3(std::numeric_limits<float>::lowest());
        bool found = false;
        for (const auto& stack : m_EmitterStacks) {
            if (!stack.Visible || !stack.Enabled) continue;
            const auto transform = stack.GetWorldTransform();
            const auto* system = stack.System.get();
            if (!system || system->GetActiveParticleCount() == 0) {
                minimum = glm::min(minimum, transform.Translation - glm::vec3(0.1f));
                maximum = glm::max(maximum, transform.Translation + glm::vec3(0.1f));
                found = true;
                continue;
            }
            const auto& pool = system->GetPool();
            for (uint32_t i = 0; i < pool.GetActiveCount(); ++i) {
                auto position = pool.GetPositions()[i];
                auto velocity = pool.GetVelocities()[i];
                float radius = std::abs(pool.GetSizes()[i]) * 0.5f;
                if (stack.Config.SimulationSpace == ParticleSimulationSpace::Local) {
                    position = transform.Translation + transform.Rotation * (position * transform.Scale);
                    radius *= std::max({transform.Scale.x, transform.Scale.y, transform.Scale.z});
                    velocity = transform.Rotation * (velocity * transform.Scale);
                }
                const float stretch = stack.Config.Orientation == ParticleOrientation::VelocityAligned
                                          ? std::max(1.0f, glm::length(velocity) * 0.25f) : 1.0f;
                radius *= std::sqrt(1 + stretch * stretch); // Conservative rotated quad, including velocity stretch.
                if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) || !std::isfinite(radius)) continue;
                minimum = glm::min(minimum, position - glm::vec3(radius));
                maximum = glm::max(maximum, position + glm::vec3(radius));
                found = true;
            }
            if (stack.OutputKind == VFXOutputKind::Ribbon && stack.RibbonBuilder.GetOutput().HasBounds) {
                const auto& rbOut = stack.RibbonBuilder.GetOutput();
                minimum = glm::min(minimum, rbOut.BoundsMin);
                maximum = glm::max(maximum, rbOut.BoundsMax);
                found = true;
            }
        }
        return found;
    }

    void VFXStudioPanel::FramePreview() {
        glm::vec3 minimum, maximum;
        if (!GetPreviewBounds(minimum, maximum)) {
            m_CameraTarget = glm::vec3(0);
            m_CameraDistance = 5;
            return;
        }
        m_CameraTarget = (minimum + maximum) * 0.5f;
        const float aspect = float(m_ViewportWidth) / float(std::max(1u, m_ViewportHeight));
        const float halfFov = std::atan(std::tan(glm::radians(27.5f)) * std::min(1.0f, aspect));
        m_CameraDistance = std::clamp(glm::length(maximum - minimum) * 0.6f / std::sin(halfFov), 0.5f, 500.0f);
    }

    PerspectiveCamera VFXStudioPanel::CreatePreviewCamera(float width, float height) const {
        PerspectiveCamera camera(55.0f, std::max(1.0f, width) / std::max(1.0f, height), 0.1f, 1000.0f);
        const float yaw = glm::radians(m_CameraYaw), pitch = glm::radians(m_CameraPitch);
        const glm::vec3 position = m_CameraTarget + m_CameraDistance * glm::vec3(
            std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
        camera.SetViewMatrix(glm::lookAt(position, m_CameraTarget, glm::vec3(0, 1, 0)), position);
        return camera;
    }

    bool VFXStudioPanel::Undo() {
        if (m_StudioMode == VFXStudioMode::Stack) {
            SyncCurrentStackConfig();
            m_Document.CommitTransaction("Edit Emitter Modules");
        }
        if (!m_Document.Undo())
            return false;
        SyncStacksFromDocument();
        return true;
    }
    bool VFXStudioPanel::Redo() {
        if (m_StudioMode == VFXStudioMode::Stack) {
            SyncCurrentStackConfig();
            m_Document.CommitTransaction("Edit Emitter Modules");
        }
        if (!m_Document.Redo())
            return false;
        SyncStacksFromDocument();
        return true;
    }
    void VFXStudioPanel::SyncCurrentStackConfig() {
        if (auto *stack = GetCurrentEmitterStack()) {
            if (!ParticleEmitterConfigsEqual(stack->Config, m_Config)) {
                stack->Config = m_Config;
                if (stack->System)
                    stack->System->SetConfig(m_Config);
            }
            SyncDocumentFromStacks();
        }
    }

    void VFXStudioPanel::SetEmitterConfig(const ParticleEmitterConfig& config) {
        m_Config = config;
        SyncCurrentStackConfig();
        ResetPreview();
    }

    void VFXStudioPanel::OpenEntityEffect(Entity entity) {
        if (!entity || !entity.HasComponent<VFXComponent>())
            return;
        if (m_Document.IsDirty()) {
            m_Diagnostics = {{VFXDiagnosticSeverity::Warning, "UNSAVED_EFFECT", "",
                              "Save or discard the working effect before opening a scene emitter."}};
            return;
        }
        m_AssetDocumentMode = false;
        m_SelectedEntity = {};
        SetSelectedEntity(entity);
    }

    void VFXStudioPanel::SetSelectedEntity(Entity entity) {
        // 1. Guard against re-binding the same entity repeatedly (fixes frame-by-frame selection and preview reset)
        if (m_SelectedEntity == entity && entity) {
            if (entity.HasComponent<VFXComponent>()) {
                return;
            }
        }

        // 2. If entity is invalid or does not have VFXComponent, record binding and preserve working state
        if (!entity || !entity.HasComponent<VFXComponent>()) {
            m_SelectedEntity = entity;
            return;
        }

        m_SelectedEntity = entity;
        if (m_Document.IsDirty() || m_AssetDocumentMode)
            return;
        auto& vfx = m_SelectedEntity.GetComponent<VFXComponent>();
        if (vfx.BindingMode == VFXBindingMode::Reference) {
            if (auto* scene = m_SelectedEntity.GetScene()) {
                if (const auto* inst = scene->GetVFXSystem().GetEntityInstance(*scene, static_cast<entt::entity>(m_SelectedEntity))) {
                    m_Document.LoadDefinition(inst->EffectiveDefinition);
                    SyncStacksFromDocument();
                    return;
                }
            }
            std::vector<VFXDiagnostic> diags;
            if (const auto rec = VFXResourceCache::GetShared().Acquire(vfx.EffectAsset, vfx.AssetPath, &diags)) {
                m_Document.LoadDefinition(rec->Definition);
                SyncStacksFromDocument();
                return;
            }
        }
        m_Document.LoadDefinition(vfx.InlineDefinition);
        SyncStacksFromDocument();
    }

    VFXTransportHooks VFXStudioPanel::MakeTransportHooks() {
        VFXTransportHooks hooks;
        hooks.StepFixed = [this](float dt, bool suppressExternalCallbacks) {
            StepFixedInternal(dt, suppressExternalCallbacks);
        };
        hooks.Reset = [this]() {
            for (auto& stack : m_EmitterStacks) {
                stack.Initialize(m_Document.GetDefinition().Seed);
                if (stack.System) {
                    stack.System->Reset();
                    stack.System->SetEmitting(stack.Enabled && !stack.TriggerOnly);
                }
                stack.GpuSimulationTime = 0.0f;
                stack.GpuCycleTime = 0.0f;
                stack.GpuPendingDeltaTime = 0.0f;
                stack.GpuEmissionAccumulator = 0.0f;
                stack.GpuPendingSpawns = 0u;
                stack.GpuResetPending = true;
                stack.GpuLogicalTickID += 1ull;
                stack.GpuBridgePositionsAndScales.clear();
                stack.GpuBridgeVelocitiesAndSalts.clear();
                stack.GpuBridgeColors.clear();
            }
        };
        hooks.SetEmitting = [this](bool emitting) {
            for (auto& stack : m_EmitterStacks) {
                if (stack.System) {
                    stack.System->SetEmitting(emitting && stack.Enabled && !stack.TriggerOnly);
                }
            }
        };
        hooks.Prewarm = [this]() {
            const float fixedStep = static_cast<float>(std::max(m_Clock.StepSeconds, 1e-4));
            for (auto& stack : m_EmitterStacks) {
                if (stack.System && stack.Enabled && !stack.TriggerOnly && stack.Config.PlayOnAwake &&
                    stack.Config.PrewarmTime > 0.0f) {
                    const auto t = stack.GetWorldTransform();
                    stack.System->SetEmitterTransform(t.Translation, t.Rotation, t.Scale);
                    stack.System->Prewarm(stack.Config.PrewarmTime, fixedStep);
                }
            }
        };
        return hooks;
    }

    void VFXStudioPanel::SyncTransportOutputs() {
        m_Clock.Tick = m_Transport.GetCurrentTick();
        m_PlaybackScrubberTime = m_Transport.GetCurrentTimeSeconds();
        m_IsSeeking = m_Transport.IsSeekPending();
        m_TargetSeekTick = m_Transport.GetTargetSeekTick();
        m_IsPlaying = (m_Transport.GetState() == VFXPlaybackState::Playing);
    }

    void VFXStudioPanel::StepFixedInternal(float stepTime, bool suppressExternalCallbacks) {
        const bool allowEmitState =
            (m_Transport.GetState() != VFXPlaybackState::Draining && m_Transport.GetState() != VFXPlaybackState::Stopped);
        for (auto& stack : m_EmitterStacks) {
            if (!stack.System)
                continue;
            const auto t = stack.GetWorldTransform();
            stack.System->SetEmitterTransform(t.Translation, t.Rotation, t.Scale);
            stack.System->SetSuppressExternalCallbacks(suppressExternalCallbacks);
            stack.System->GetConfig().Collision.WorldRaycast = {};
            if (m_PhysicsScene &&
                stack.Config.Collision.CollisionMode == ParticleCollisionMode::ScenePhysics) {
                stack.System->GetConfig().Collision.WorldRaycast =
                    [this](const glm::vec3 &origin, const glm::vec3 &direction, float distance,
                           glm::vec3 &point, glm::vec3 &normal) {
                        RayCastHit hit;
                        if (!m_PhysicsScene->CastRay(origin, direction, distance, hit))
                            return false;
                        point = hit.Position;
                        normal = hit.Normal;
                        return true;
                    };
            }
            if (allowEmitState) {
                stack.System->SetEmitting(stack.Enabled && !stack.TriggerOnly);
            }
            stack.System->GetConfig().Looping = m_IsLooping && stack.Config.Looping;
            if (stack.Enabled) {
                if (stack.ResolvedRoute == VFXExecutionRoute::GPU) {
                    stack.GpuSimulationTime += stepTime;
                    stack.GpuPendingDeltaTime += stepTime;
                    stack.GpuLogicalTickID += 1ull;
                    if (allowEmitState && stack.Config.PlayOnAwake && stack.Config.EmissionRate > 0.0f) {
                        stack.GpuEmissionAccumulator += stack.Config.EmissionRate * stepTime;
                        const uint32_t emitN = static_cast<uint32_t>(std::floor(stack.GpuEmissionAccumulator));
                        stack.GpuEmissionAccumulator -= static_cast<float>(emitN);
                        stack.GpuPendingSpawns += emitN;
                    }
                } else {
                    stack.System->Update(stepTime, t.Translation, t.Rotation, t.Scale);
                    const uint64_t currentTp = stack.System->GetTeleportCutCount();
                    const bool tpCut = (currentTp != stack.ObservedTeleportCount);
                    stack.ObservedTeleportCount = currentTp;
                    if (stack.OutputKind == VFXOutputKind::Ribbon) {
                        const glm::mat4 localToWorld =
                            glm::translate(glm::mat4(1.0f), t.Translation) *
                            glm::mat4_cast(t.Rotation) *
                            glm::scale(glm::mat4(1.0f), t.Scale);
                        stack.RibbonBuilder.Update(
                            stack.System->GetPool(), stack.Config, 1u, stepTime, tpCut, localToWorld);
                    }
                }
            }
            stack.System->SetSuppressExternalCallbacks(false);
        }
        SceneVFXSystem::DispatchEffectEvents(m_EmitterStacks);
    }

    void VFXStudioPanel::ResetPreview() {
        const bool wasPaused = (m_Transport.GetState() == VFXPlaybackState::Paused);
        VFXTransportConfig cfg = m_Transport.GetConfig();
        cfg.FixedStepSeconds = m_Clock.StepSeconds;
        m_Transport.SetConfig(cfg);
        m_Transport.SetPlaybackSpeed(m_Clock.PlaybackSpeed);
        m_Clock.Accumulator = 0.0;
        m_Transport.Restart(MakeTransportHooks());
        if (wasPaused) {
            m_Transport.Pause();
        }
        SyncTransportOutputs();
    }

    void VFXStudioPanel::PlayPreview() {
        m_Transport.Play(MakeTransportHooks());
        SyncTransportOutputs();
    }

    void VFXStudioPanel::PausePreview() {
        m_Transport.Pause(); // Pause the clock, not the authored emission state used by Step/Seek.
        SyncTransportOutputs();
    }

    void VFXStudioPanel::StopPreview() {
        m_Clock.Accumulator = 0.0;
        m_Transport.StopAndClear(MakeTransportHooks());
        SyncTransportOutputs();
    }

    void VFXStudioPanel::Step(float stepTime) {
        VFXTransportConfig cfg = m_Transport.GetConfig();
        cfg.FixedStepSeconds = m_Clock.StepSeconds;
        m_Transport.SetConfig(cfg);
        if (stepTime > 0.0f && std::abs(static_cast<double>(stepTime) - m_Clock.StepSeconds) > 1e-6) {
            StepFixedInternal(stepTime, false);
            m_Clock.Tick++;
            m_PlaybackScrubberTime += stepTime;
            return;
        }
        m_Transport.StepSingleFixedTick(MakeTransportHooks(), false);
        SyncTransportOutputs();
    }

    void VFXStudioPanel::SeekTo(float targetTime) {
        if (targetTime < 0.0f) targetTime = 0.0f;
        if (!std::isfinite(targetTime))
            return;
        float maxDuration = 0.0f;
        for (const auto &stack : m_EmitterStacks)
            maxDuration = std::max(maxDuration, stack.Config.Duration);
        VFXTransportConfig cfg = m_Transport.GetConfig();
        cfg.FixedStepSeconds = m_Clock.StepSeconds;
        cfg.MaxSeekDurationSeconds = std::max(maxDuration, 1.0f);
        m_Transport.SetConfig(cfg);
        m_Transport.Seek(targetTime, MakeTransportHooks());
        SyncTransportOutputs();
    }

    void VFXStudioPanel::TriggerBurst(uint32_t count) {
        if (!m_EmitterStacks.empty()) {
            auto& stack = m_EmitterStacks[m_SelectedStackIndex];
            if (stack.ResolvedRoute == VFXExecutionRoute::GPU) {
                stack.GpuPendingSpawns += count;
                stack.GpuLogicalTickID += 1ull;
            } else if (stack.System) {
                const auto t = stack.GetWorldTransform();
                stack.System->EmitBurst(count, t.Translation, t.Rotation, t.Scale);
            }
        }
    }

    void VFXStudioPanel::OnUpdate(Timestep ts) {
        PollGraphCompileResults();
        if (!m_IsOpen) return;

        VFXTransportConfig cfg = m_Transport.GetConfig();
        cfg.FixedStepSeconds = m_Clock.StepSeconds;
        m_Transport.SetConfig(cfg);
        m_Transport.SetPlaybackSpeed(m_Clock.PlaybackSpeed);
        m_Transport.Pump(ts.GetSeconds(), MakeTransportHooks());
        SyncTransportOutputs();
    }

    void VFXStudioPanel::TickBackground() {
        // Throttled background maintenance for inactive workspace tabs: avoid mutating
        // user scene VFX instances or executing preview GPU renders off-screen.
        if (m_Transport.GetState() != VFXPlaybackState::Playing) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (m_HasBackgroundTickTime && (now - m_LastBackgroundTickTime) < std::chrono::milliseconds(100)) {
            return;
        }
        m_LastBackgroundTickTime = now;
        m_HasBackgroundTickTime = true;
        ++m_BackgroundTickCount;
        // Advance isolated panel preview clock conservatively without external scene callbacks or GPU render dispatch.
        VFXTransportConfig cfg = m_Transport.GetConfig();
        cfg.FixedStepSeconds = m_Clock.StepSeconds;
        m_Transport.SetConfig(cfg);
        m_Transport.SetPlaybackSpeed(m_Clock.PlaybackSpeed);
        m_Transport.StepSingleFixedTick(MakeTransportHooks(), true);
        SyncTransportOutputs();
    }

    void VFXStudioPanel::DrawGrid(const glm::mat4& viewProj, float radius) {
        if (!m_ShowGroundGrid || !m_GridShader || m_GridVAO == 0 || !glad_glBindVertexArray || !glad_glDrawArrays) return;

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_DEPTH_TEST);

        m_GridShader->Bind();
        m_GridShader->SetMat4("u_ViewProjection", viewProj);

        glBindVertexArray(m_GridVAO);
        glDrawArrays(GL_LINES, 0, (20 + 1) * 4);
        glBindVertexArray(0);

        glEnable(GL_DEPTH_TEST);
    }

    void VFXStudioPanel::RenderPreview(float width, float height) {
        if (width <= 0 || height <= 0) return;
        PollGraphCompileResults();

        u32 reqW = static_cast<u32>(width);
        u32 reqH = static_cast<u32>(height);
        if (reqW > 0 && reqH > 0 && (reqW != m_ViewportWidth || reqH != m_ViewportHeight)) {
            m_ViewportWidth = reqW;
            m_ViewportHeight = reqH;
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                m_RHIViewport->Resize(m_ViewportWidth, m_ViewportHeight);
            }
            if (m_Framebuffer) {
                m_Framebuffer=Framebuffer::Create({m_ViewportWidth,m_ViewportHeight,1,false});
            }
        }

        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
            auto studio=m_PreviewScene->CreateEntity("Preview studio light");
            studio.AddComponent<DirectionalLightComponent>().CastShadows=false;
            m_PreviewEntity = m_PreviewScene->CreateEntity("VFX Preview");
            m_PreviewEntity.AddComponent<VFXComponent>();
            for (int axis = 0; axis < 2; ++axis)
                for (int line = -10; line <= 10; ++line) {
                    auto entity = m_PreviewScene->CreateEntity("Preview Grid");
                    auto &tc = entity.GetComponent<TransformComponent>();
                    tc.Translation = axis == 0 ? glm::vec3(line * 0.5f, 0, 0) : glm::vec3(0, 0, line * 0.5f);
                    tc.Scale = axis == 0 ? glm::vec3(0.006f, 0.004f, 10) : glm::vec3(10, 0.004f, 0.006f);
                    auto &material = entity.AddComponent<MaterialComponent>();
                    material.AlbedoColor = line == 0 ? (axis == 0 ? glm::vec4(0.12f, 0.18f, 0.35f, 1)
                                                                  : glm::vec4(0.35f, 0.12f, 0.12f, 1))
                                                     : glm::vec4(0.08f, 0.09f, 0.1f, 1);
                    material.EnableSpecularHighlights = false;
                    material.EnableEnvironmentReflections = false;
                    m_PreviewGrid.push_back(entity);
                }
        }
        for (auto entity : m_PreviewGrid) {
            if (m_ShowGroundGrid && !entity.HasComponent<MeshInstance3D>()) {
                auto& mi = entity.AddComponent<MeshInstance3D>();
                mi.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                mi.AssetPath = "builtin://cube";
            }
            if (!m_ShowGroundGrid && entity.HasComponent<MeshInstance3D>())
                entity.RemoveComponent<MeshInstance3D>();
        }
        auto& component = m_PreviewEntity.GetComponent<VFXComponent>();
        component.Active = true;
        component.AutoPlay = true;
        component.Visible = true;
        const auto previewHandle = m_PreviewScene->GetVFXSystem().EnsureInstance(
            *m_PreviewScene, static_cast<entt::entity>(m_PreviewEntity));
        if (auto* previewInst = m_PreviewScene->GetVFXSystem().GetInstance(previewHandle)) {
            previewInst->Emitters.clear();
            // This private scene renders the panel-owned systems. It is never ticked and never shares user scene
            // systems.
            for (auto& stack : m_EmitterStacks) {
                VFXRuntimeEmitterStack renderStack;
                renderStack.SetDefinition(stack.GetDefinition());
                renderStack.Visible = stack.Visible;
                renderStack.System = stack.System;
                renderStack.RibbonBuilder = stack.RibbonBuilder;
                renderStack.ObservedTeleportCount = stack.ObservedTeleportCount;
                renderStack.Texture = stack.Texture;
                renderStack.NormalMap = stack.NormalMap;
                renderStack.ResolvedRoute = stack.ResolvedRoute;
                renderStack.GpuPoolKey = stack.GpuPoolKey;
                renderStack.GpuPoolCapacity = stack.GpuPoolCapacity;
                renderStack.GpuCustomShaderKey = stack.GpuCustomShaderKey;
                renderStack.GpuLogicalTickID = stack.GpuLogicalTickID;
                renderStack.GpuSimulationTime = stack.GpuSimulationTime;
                renderStack.GpuPendingDeltaTime = stack.GpuPendingDeltaTime;
                renderStack.GpuPendingSpawns = stack.GpuPendingSpawns;
                renderStack.GpuResetPending = stack.GpuResetPending;
                renderStack.GpuBridgePositionsAndScales = std::move(stack.GpuBridgePositionsAndScales);
                renderStack.GpuBridgeVelocitiesAndSalts = std::move(stack.GpuBridgeVelocitiesAndSalts);
                renderStack.GpuBridgeColors = std::move(stack.GpuBridgeColors);
                stack.GpuBridgePositionsAndScales.clear();
                stack.GpuBridgeVelocitiesAndSalts.clear();
                stack.GpuBridgeColors.clear();
                stack.GpuPendingDeltaTime = 0.0f;
                stack.GpuPendingSpawns = 0u;
                stack.GpuResetPending = false;
                previewInst->Emitters.push_back(std::move(renderStack));
            }
        }

        auto camera = CreatePreviewCamera(width, height);

        SceneRenderSettings settings = m_HasSceneRenderSettings ? m_SceneRenderSettings : SceneRenderSettings{};
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableStudioLightLobes = false;
        settings.EnableParticles = true;
        settings.ClearColor = m_PreviewBackground;

        ViewRequest request;
        request.Kind = RenderViewKind::VFXPreview;
        request.Width = m_ViewportWidth;
        request.Height = m_ViewportHeight;
        request.Camera = camera;
        request.Settings = settings;
        request.Name = "VFXPreview";

        if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid()) {
            if (!m_RHIViewport->SetRenderOptions(settings)) return;
            request.ColorTarget = m_RHIViewport->GetColorTexture();
            request.DepthTarget = m_RHIViewport->GetDepthTexture();
            request.ViewTargets = m_RHIViewport->GetTargets();
        } else if (m_Framebuffer) {
            request.GLTargetFBO = m_Framebuffer;
        }

        RenderService::Get().RenderView(*m_PreviewScene, request);
    }

    void VFXStudioPanel::DrawDocumentDialogs() {
            if (m_RequestFileDialog) {
                m_RequestFileDialog = false;
                m_EffectSearch[0] = 0;
                m_EffectFiles.clear();
                std::error_code error;
                const auto root = FileSystem::GetAssetDirectory();
                for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, error), end;
                     !error && it != end; it.increment(error)) {
                    if (!it->is_regular_file(error)) continue;
                    const auto path = it->path();
                    const auto extension = PathToUtf8(path.extension());
                    if (extension == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::ParticleEmitter)
                        m_EffectFiles.push_back(path);
                }
                std::sort(m_EffectFiles.begin(), m_EffectFiles.end());
                if (!m_Document.GetFilePath().empty()) strncpy_s(m_FilePath, m_Document.GetFilePath().c_str(), sizeof(m_FilePath) - 1);
                ImGui::OpenPopup("Effect File");
            }
            if (ImGui::BeginPopup("Effect File")) {
                ImGui::SetNextItemWidth(440);
                ImGui::InputText("Asset path", m_FilePath, sizeof(m_FilePath));
                if (m_FileAction == 1) {
                    ImGui::SetNextItemWidth(440);
                    ImGui::InputTextWithHint("##EffectSearch", "Search project effects...", m_EffectSearch, sizeof(m_EffectSearch));
                    ImGuiTextFilter filter(m_EffectSearch);
                    ImGui::BeginChild("Project Effects", ImVec2(440, 220), true);
                    for (const auto& path : m_EffectFiles) {
                        std::error_code error;
                        const auto relative = std::filesystem::relative(path, FileSystem::GetAssetDirectory(), error);
                        const auto label = error ? PathToUtf8(path) : PathToUtf8(relative);
                        if (filter.PassFilter(label.c_str()) && ImGui::Selectable(label.c_str()))
                            strncpy_s(m_FilePath, PathToUtf8(path).c_str(), sizeof(m_FilePath) - 1);
                    }
                    if (m_EffectFiles.empty()) ImGui::TextDisabled("No particle effect assets in this project.");
                    ImGui::EndChild();
                }
                if (ImGui::Button(m_FileAction == 1 ? "Open" : "Save As")) {
                    bool ok = m_FileAction == 1 ? OpenDocument(m_FilePath) : SaveDocumentAs(std::string(m_FilePath));
                    if (ok || m_PendingAction)
                        ImGui::CloseCurrentPopup();
                }
                for (const auto& diagnostic : m_Diagnostics) ImGui::TextWrapped("%s", diagnostic.Message.c_str());
                ImGui::EndPopup();
            }
            if (m_PendingAction)
                ImGui::OpenPopup("Unsaved Effect");
            if (ImGui::BeginPopupModal("Unsaved Effect", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::TextUnformatted("Save or discard the current effect before continuing.");
                ImGui::SetNextItemWidth(440);
                ImGui::InputText("Save path", m_FilePath, sizeof(m_FilePath));
                auto proceed = [&]() {
                    const auto action = m_PendingAction;
                    const auto path = m_PendingPath;
                    m_PendingAction = 0;
                    m_DiscardApproved = true;
                    if (action == 1)
                        NewDocument(path);
                    else if (action == 2)
                        OpenDocument(path);
                    else if (action == 3) {
                        m_Document.DiscardChanges();
                        SyncStacksFromDocument();
                        m_DiscardApproved = true;
                        m_IsOpen = false;
                    }
                    ImGui::CloseCurrentPopup();
                };
                if (ImGui::Button("Save and Continue")) {
                    bool saved =
                        m_Document.GetFilePath().empty() ? SaveDocumentAs(std::string(m_FilePath)) : SaveDocument();
                    if (saved)
                        proceed();
                }
                ImGui::SameLine();
                if (ImGui::Button("Discard"))
                    proceed();
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) {
                    m_PendingAction = 0;
                    ImGui::CloseCurrentPopup();
                }
                for (const auto& diagnostic : m_Diagnostics) ImGui::TextWrapped("%s", diagnostic.Message.c_str());
                ImGui::EndPopup();
            }
    }

    void VFXStudioPanel::DrawEmitterStackColumn(float width, float height) {
        ImGui::BeginChild("VFX_EmitterStack_Column", ImVec2(width, height), true);
        {
            std::string docTitle = m_Document.GetDefinition().Name;
            if (m_Document.IsDirty()) docTitle += " *";
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "%s", docTitle.c_str());

            if (ImGui::Button("New", ImVec2(38, 20))) {
                NewDocument();
            }
            ImGui::SameLine();
            if (ImGui::Button("Save", ImVec2(40, 20))) {
                if (m_Document.GetFilePath().empty()) {
                    m_FileAction = 2;
                    m_RequestFileDialog = true;
                } else
                    SaveDocument();
            }
            ImGui::SameLine();
            if (ImGui::Button("Undo", ImVec2(40, 20))) {
                Undo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Redo", ImVec2(40, 20))) {
                Redo();
            }

            if (ImGui::Button("Open...")) {
                m_FileAction = 1;
                m_RequestFileDialog = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Save As...")) {
                m_FileAction = 2;
                m_RequestFileDialog = true;
            }
            for (const auto &diag : m_Diagnostics)
                ImGui::TextWrapped("%s", diag.Message.c_str());

            char effectName[256]{};
            strncpy_s(effectName, m_Document.GetDefinition().Name.c_str(), sizeof(effectName) - 1);
            if (ImGui::InputText("Effect", effectName, sizeof(effectName)))
                m_Document.SetEffectName(effectName);
            int seed = static_cast<int>(m_Document.GetDefinition().Seed);
            if (ImGui::InputInt("Seed", &seed)) {
                auto definition = m_Document.GetDefinition();
                definition.Seed = static_cast<uint32_t>(seed);
                m_Document.ReplaceDefinition(definition, "Change Effect Seed");
                SyncStacksFromDocument();
            }
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Emitter Stacks");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
            if (ImGui::Button("+", ImVec2(22.0f, 20.0f))) {
                std::string newName = "Emitter " + std::to_string(m_EmitterStacks.size() + 1);
                AddEmitterStack(newName, ParticleEmitterConfig::CreateNeutral());
            }

            ImGui::Separator();
            ImGui::Spacing();

            for (size_t i = 0; i < m_EmitterStacks.size(); ++i) {
                ImGui::PushID(m_EmitterStacks[i].Id.c_str());
                ImGui::BeginGroup();
                bool isSelected = (i == m_SelectedStackIndex);
                if (isSelected) {
                    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.2f, 0.45f, 0.7f, 0.8f));
                }

                // Enabled toggle
                if (ImGui::Checkbox("##Enabled", &m_EmitterStacks[i].Enabled)) {
                    if (m_EmitterStacks[i].System)
                        m_EmitterStacks[i].System->SetEmitting(m_EmitterStacks[i].Enabled &&
                                                               !m_EmitterStacks[i].TriggerOnly);
                    SyncDocumentFromStacks();
                }
                ImGui::SameLine();

                // Selectable stack row
                std::string label = m_EmitterStacks[i].Name.empty() ? ("Emitter " + std::to_string(i)) : m_EmitterStacks[i].Name;
                if (ImGui::Selectable(label.c_str(), isSelected, 0, ImVec2(ImGui::GetContentRegionAvail().x - 30.0f, 22.0f))) {
                    SelectEmitterStack(i);
                }

                if (isSelected) {
                    ImGui::PopStyleColor();
                }

                // Visibility toggle
                ImGui::SameLine();
                bool vis = m_EmitterStacks[i].Visible;
                if (ImGui::SmallButton(vis ? "V" : "H")) {
                    m_EmitterStacks[i].Visible = !vis;
                }

                ImGui::EndGroup();

                // Right click context menu on row
                if (ImGui::BeginPopupContextItem("Emitter Actions")) {
                    if (ImGui::MenuItem("Duplicate Emitter")) {
                        DuplicateEmitterStack(i);
                    }
                    if (ImGui::MenuItem("Move Up", nullptr, false, i > 0)) {
                        ReorderEmitterStack(i, i - 1);
                    }
                    if (ImGui::MenuItem("Move Down", nullptr, false, i + 1 < m_EmitterStacks.size())) {
                        ReorderEmitterStack(i, i + 1);
                    }
                    if (ImGui::MenuItem("Solo Preview"))
                        for (size_t j = 0; j < m_EmitterStacks.size(); ++j)
                            m_EmitterStacks[j].Visible = j == i;
                    if (ImGui::MenuItem("Show All"))
                        for (auto &stack : m_EmitterStacks)
                            stack.Visible = true;
                    if (ImGui::MenuItem("Delete Emitter")) {
                        RemoveEmitterStack(i);
                        ImGui::EndPopup();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::EndPopup();
                }

                ImGui::PopID();
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Stack statistics
            uint32_t totalParticles = 0;
            for (const auto& s : m_EmitterStacks) {
                if (s.System) totalParticles += s.System->GetActiveParticleCount();
            }
            ImGui::TextDisabled("Total VFX Stats:");
            ImGui::Text("Emitters: %zu", m_EmitterStacks.size());
            ImGui::Text("Total P: %u", totalParticles);
        }
        ImGui::EndChild();
    }

    void VFXStudioPanel::DrawTransportBar() {
        const auto next = [](float width) {
            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <
                ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine();
        };
        if (ImGui::Button(m_IsPlaying ? "Pause" : "Play")) {
            if (m_IsPlaying) PausePreview(); else PlayPreview();
        }
        next(45);
        if (ImGui::Button("Stop")) StopPreview();
        next(50);
        if (ImGui::Button("Restart")) ResetPreview();
        next(45);
        if (ImGui::Button("Step")) {
            PausePreview(); Step();
            m_PlaybackScrubberTime = static_cast<float>(m_Clock.Tick * m_Clock.StepSeconds);
        }
        next(100);
        ImGui::SetNextItemWidth(80);
        ImGui::SliderFloat("##Speed", &m_Clock.PlaybackSpeed, 0.1f, 3, "%.1fx");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preview playback speed");
        next(100);
        ImGui::SetNextItemWidth(90);
        ImGui::InputInt("##BurstCount", &m_PreviewBurstCount);
        m_PreviewBurstCount = std::clamp(m_PreviewBurstCount, 1, 20000);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Manual preview burst count; this does not edit Emission");
        next(45);
        ImGui::BeginDisabled(m_EmitterStacks.empty());
        if (ImGui::Button("Emit")) TriggerBurst(static_cast<uint32_t>(m_PreviewBurstCount));
        ImGui::EndDisabled();
        next(120);
        if (ImGui::Button("Preview Settings")) ImGui::OpenPopup("Preview Settings");
        if (ImGui::BeginPopup("Preview Settings")) {
            if (ImGui::Checkbox("Allow authored looping", &m_IsLooping)) ResetPreview();
            ImGui::Checkbox("Ground grid", &m_ShowGroundGrid);
            ImGui::Checkbox("Live bounds", &m_ShowBounds);
            ImGui::ColorEdit3("Background", glm::value_ptr(m_PreviewBackground));
            if (ImGui::Button("Frame Effect")) FramePreview();
            ImGui::SameLine();
            if (ImGui::Button("Reset Camera")) {
                m_CameraDistance = 5; m_CameraPitch = 20; m_CameraYaw = 45;
                m_CameraTarget = glm::vec3(0);
            }
            ImGui::TextDisabled("Preview settings do not modify the asset.");
            ImGui::EndPopup();
        }
        float duration = 1;
        uint32_t count = 0;
        for (const auto& stack : m_EmitterStacks) {
            duration = std::max(duration, stack.Config.Duration);
            if (stack.System) count += stack.System->GetActiveParticleCount();
        }
        ImGui::SetNextItemWidth(-1);
        float time = m_PlaybackScrubberTime;
        if (ImGui::SliderFloat("##Timeline", &time, 0, duration, "%.2f s")) SeekTo(time);
        ImGui::TextDisabled("%u particles | %.2f s%s", count, m_PlaybackScrubberTime, m_IsSeeking ? " | Seeking..." : "");
    }

    bool VFXStudioPanel::BeginModule(ParticleModule module) {
        const char* name = GetParticleModuleName(module);
        bool* enabled = GetParticleModuleToggle(m_Config, module);
        ImGuiTextFilter filter(m_ModuleSearch);
        if (!filter.PassFilter(name) || (m_EnabledModulesOnly && enabled && !*enabled)) return false;
        ImGui::PushID(static_cast<int>(module));
        if (enabled) {
            ImGui::Checkbox("##Enabled", enabled);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable this module without losing its authored values");
            ImGui::SameLine();
        }
        const bool open = ImGui::CollapsingHeader(name, module == ParticleModule::Main ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        if (ImGui::BeginPopupContextItem("Module Actions")) {
            if (ImGui::MenuItem("Reset Module")) {
                ResetParticleModule(m_Config, module);
                if (module == ParticleModule::Renderer) if (auto* stack = GetCurrentEmitterStack()) stack->Resources.MaterialPath.clear();
                SyncCurrentStackConfig();
                ResetPreview();
            }
            if (ImGui::MenuItem("Copy Module")) {
                m_ModuleClipboard = m_Config;
                if (module == ParticleModule::Renderer) if (auto* stack = GetCurrentEmitterStack()) m_ModuleClipboard.MaterialPath = stack->Resources.MaterialPath;
                m_CopiedModule = module;
                m_HasModuleClipboard = true;
            }
            if (ImGui::MenuItem("Paste Module", nullptr, false, m_HasModuleClipboard && m_CopiedModule == module)) {
                auto candidate = m_Config;
                CopyParticleModule(candidate, m_ModuleClipboard, module);
                auto effect = m_Document.GetDefinition();
                if (auto* stack = GetCurrentEmitterStack()) if (auto* emitter = effect.FindEmitter(stack->Id)) emitter->Config = candidate;
                std::vector<std::string> errors;
                if (ValidateSubEmitterGraph(effect, errors)) {
                    m_Config = std::move(candidate);
                    if (module == ParticleModule::Renderer) if (auto* stack = GetCurrentEmitterStack()) stack->Resources.MaterialPath = m_Config.MaterialPath;
                    SyncCurrentStackConfig();
                    ResetPreview();
                } else {
                    m_Diagnostics.clear();
                    for (const auto& error : errors) m_Diagnostics.push_back({VFXDiagnosticSeverity::Error, "INVALID_MODULE_PASTE", "", error});
                }
            }
            ImGui::EndPopup();
        }
        if (!open) { ImGui::PopID(); return false; }
        ImGui::BeginDisabled(enabled && !*enabled);
        return true;
    }

    void VFXStudioPanel::EndModule() {
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void VFXStudioPanel::DrawMainModule() {
        if (BeginModule(ParticleModule::Main)) {
            if (auto *stack = GetCurrentEmitterStack()) {
                ImGui::Checkbox("Trigger Only", &stack->TriggerOnly);
                const char* routeModes[] = { "Auto", "CPU Authoritative", "GPU Compute" };
                int currentRoute = static_cast<int>(stack->RequestedRoute);
                if (ImGui::Combo("Simulation Route", &currentRoute, routeModes, IM_ARRAYSIZE(routeModes))) {
                    stack->RequestedRoute = static_cast<VFXExecutionRoute>(currentRoute);
                    SyncDocumentFromStacks();
                }
                const char* outputKinds[] = { "Billboard", "Ribbon Strip", "Mesh Instance" };
                int currentOutput = static_cast<int>(stack->OutputKind);
                if (ImGui::Combo("Output Kind", &currentOutput, outputKinds, IM_ARRAYSIZE(outputKinds))) {
                    stack->OutputKind = static_cast<VFXOutputKind>(currentOutput);
                    SyncDocumentFromStacks();
                }
                ImGui::DragFloat3("Emitter Offset", glm::value_ptr(stack->LocalTransform.Translation), 0.01f);
                glm::vec3 rotation = glm::degrees(glm::eulerAngles(stack->LocalTransform.Rotation));
                if (ImGui::DragFloat3("Emitter Rotation", glm::value_ptr(rotation), 0.5f))
                    stack->LocalTransform.Rotation = glm::quat(glm::radians(rotation));
                ImGui::DragFloat3("Emitter Scale", glm::value_ptr(stack->LocalTransform.Scale), 0.01f, 0.001f,
                                  100.0f);
            }
            if (auto* stack = GetCurrentEmitterStack()) {
                char nameBuf[128]{};
                strncpy_s(nameBuf, stack->Name.c_str(), sizeof(nameBuf) - 1);
                if (ImGui::InputText("Emitter Name", nameBuf, sizeof(nameBuf))) {
                    SyncCurrentStackConfig();
                    m_Document.RenameEmitter(stack->Id, nameBuf);
                    // Preserve live systems and migrate any legacy name-based links before the rename.
                    for (auto& source : m_EmitterStacks) {
                        const auto* definition = m_Document.GetDefinition().FindEmitter(source.Id);
                        if (!definition) continue;
                        source.Name = definition->Name;
                        source.Config.Name = definition->Config.Name;
                        source.Config.SubEmitters = definition->Config.SubEmitters;
                        if (source.System) source.System->SetConfig(source.Config);
                    }
                    m_Config = GetCurrentEmitterStack()->Config;
                }
            }

            ImGui::DragFloat("Duration (sec)", &m_Config.Duration, 0.1f, 0.1f, 60.0f, "%.1f s");
            ImGui::Checkbox("Looping", &m_Config.Looping);
            ImGui::SameLine();
            ImGui::Checkbox("Play on Awake", &m_Config.PlayOnAwake);

            const char* spaceModes[] = { "World Space", "Local Space" };
            int currentSpace = (m_Config.SimulationSpace == ParticleSimulationSpace::Local) ? 1 : 0;
            if (ImGui::Combo("Simulation Space", &currentSpace, spaceModes, IM_ARRAYSIZE(spaceModes))) {
                m_Config.SimulationSpace = (currentSpace == 1) ? ParticleSimulationSpace::Local : ParticleSimulationSpace::World;
                SyncCurrentStackConfig();
                ResetPreview();
            }

            int maxP = static_cast<int>(m_Config.MaxParticles);
            if (ImGui::DragInt("Max Particles (Pool)", &maxP, 50, 10, 50000)) {
                m_Config.MaxParticles = static_cast<uint32_t>(std::max(10, maxP));
                SyncCurrentStackConfig();
                ResetPreview();
            }

            ImGui::DragFloatRange2("Start Lifetime", &m_Config.Lifetime.Min, &m_Config.Lifetime.Max, 0.05f, 0.05f, 30.0f, "Min: %.2f", "Max: %.2f");
            ImGui::DragFloatRange2("Start Speed", &m_Config.InitialSpeed.Min, &m_Config.InitialSpeed.Max, 0.1f, 0.0f, 100.0f, "Min: %.1f", "Max: %.1f");

            ImGui::DragFloatRange2("Start Size", &m_Config.StartSize.Min, &m_Config.StartSize.Max, 0.02f, 0.001f, 100);
            ImGui::DragFloatRange2("Start Rotation (rad)", &m_Config.StartRotation.Min, &m_Config.StartRotation.Max, 0.02f, -100, 100);
            ImGui::ColorEdit4("Start Color", glm::value_ptr(m_Config.StartColor));
            ImGui::DragFloat("Gravity Modifier", &m_Config.GravityModifier, 0.05f, -10.0f, 10.0f, "%.2fx");
            ImGui::SliderFloat("Air Drag Damping", &m_Config.Drag, 0.0f, 1.0f, "%.2f");
            EndModule();
        }
    }

    void VFXStudioPanel::DrawEmissionAndBurstsModule() {
        if (BeginModule(ParticleModule::Emission)) {
            ImGui::DragFloat("Rate over Time (P/sec)", &m_Config.EmissionRate, 1.0f, 0.0f, 2000.0f, "%.1f");

            int periodicCount = static_cast<int>(m_Config.BurstCount);
            if (ImGui::DragInt("Periodic Count", &periodicCount, 1, 0, 20000)) m_Config.BurstCount = std::max(0, periodicCount);
            ImGui::DragFloat("Periodic Interval", &m_Config.BurstInterval, 0.01f, 0, 100);
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.4f, 0.85f, 1.0f, 1.0f), "Bursts (One-shot & Periodic):");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 70.0f);
            if (ImGui::SmallButton("+ Add Burst")) {
                m_Config.Bursts.emplace_back(0.0f, 1, 1, 1, 0.0f, 1.0f);
                SyncCurrentStackConfig();
            }

            for (size_t b = 0; b < m_Config.Bursts.size(); ++b) {
                ImGui::PushID(static_cast<int>(b));
                auto& burst = m_Config.Bursts[b];

                ImGui::Separator();
                ImGui::DragFloat("Time", &burst.Time, 0.05f, 0.0f, m_Config.Duration, "%.2fs");
                int minC = static_cast<int>(burst.MinCount);
                int maxC = static_cast<int>(burst.MaxCount);
                if (ImGui::DragIntRange2("Count (Min/Max)", &minC, &maxC, 1, 1, 1000)) {
                    burst.MinCount = static_cast<uint32_t>(std::max(1, minC));
                    burst.MaxCount = static_cast<uint32_t>(std::max(minC, maxC));
                }
                int cycles = static_cast<int>(burst.Cycles);
                if (ImGui::DragInt("Cycles (0=Loop)", &cycles, 1, 0, 100)) {
                    burst.Cycles = static_cast<uint32_t>(std::max(0, cycles));
                }
                ImGui::DragFloat("Interval", &burst.Interval, 0.05f, 0.0f, 10.0f, "%.2fs");
                ImGui::SliderFloat("Probability", &burst.Probability, 0.0f, 1.0f, "%.2f");

                if (ImGui::SmallButton("Delete Burst")) {
                    m_Config.Bursts.erase(m_Config.Bursts.begin() + b);
                    SyncCurrentStackConfig();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawShapeControls() {
        if (BeginModule(ParticleModule::Shape)) {
            const char* shapeTypes[] = { "Point", "Sphere", "Hemisphere", "Box", "Cone", "Line", "Circle", "MeshSurface" };
            int currentShape = static_cast<int>(m_Config.Shape.Type);
            if (ImGui::Combo("Shape Type", &currentShape, shapeTypes, IM_ARRAYSIZE(shapeTypes))) {
                m_Config.Shape.Type = static_cast<ParticleEmitterShapeType>(currentShape);
                SyncCurrentStackConfig();
            }

            ImGui::DragFloat3("Emission Direction", glm::value_ptr(m_Config.Shape.Direction), 0.01f, -1, 1);
            switch (m_Config.Shape.Type) {
                case ParticleEmitterShapeType::Sphere:
                case ParticleEmitterShapeType::Hemisphere:
                case ParticleEmitterShapeType::Circle:
                    ImGui::DragFloat("Radius", &m_Config.Shape.Radius, 0.05f, 0.01f, 50.0f, "%.2f m");
                    ImGui::Checkbox("Surface Shell Only", &m_Config.Shape.SurfaceOnly);
                    break;
                case ParticleEmitterShapeType::Box:
                    ImGui::DragFloat3("Box Half-Extents", glm::value_ptr(m_Config.Shape.BoxExtents), 0.05f, 0.01f, 50.0f, "%.2f m");
                    ImGui::Checkbox("Surface Shell Only", &m_Config.Shape.SurfaceOnly);
                    break;
                case ParticleEmitterShapeType::Cone:
                    ImGui::DragFloat("Cone Angle (Rad)", &m_Config.Shape.ConeAngle, 0.02f, 0.01f, 1.57f, "%.2f rad");
                    ImGui::DragFloat("Cone Base Radius", &m_Config.Shape.Radius, 0.05f, 0.0f, 20.0f, "%.2f m");
                    break;
                case ParticleEmitterShapeType::Line:
                    ImGui::DragFloat("Line Length", &m_Config.Shape.LineLength, 0.05f, 0.01f, 50.0f, "%.2f m");
                    break;
                case ParticleEmitterShapeType::MeshSurface: {
                    if (DrawResourcePicker("Emitter Mesh (.kitemesh/.skelgeom)", m_Config.Shape.MeshPath, true)) {
                        m_Config.Shape.MeshSampler.reset();
                        if (!m_Config.Shape.MeshPath.empty()) {
                            m_Config.Shape.MeshSampler = std::make_shared<ParticleMeshSampler>();
                            m_Config.Shape.MeshSampler->LoadFromVFS(m_Config.Shape.MeshPath);
                        }
                        SyncCurrentStackConfig();
                    }
                    if (m_Config.Shape.MeshSampler && m_Config.Shape.MeshSampler->IsValid()) {
                        ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.4f, 1.0f), "Mesh Loaded: %zu triangles, Surface Area: %.2f",
                            m_Config.Shape.MeshSampler->GetTriangleCount(),
                            m_Config.Shape.MeshSampler->GetTotalArea());
                    } else if (!m_Config.Shape.MeshPath.empty()) {
                        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.2f, 1.0f), "Warning: Mesh failed to load or has degenerate geometry; falling back to origin point.");
                    } else {
                        ImGui::TextDisabled("No mesh assigned (fallback: emits at origin)");
                    }
                    break;
                }
                default:
                    break;
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawCurvesControls() {
        if (BeginModule(ParticleModule::Size)) {
            ImGui::DragFloatRange2("End Size", &m_Config.EndSize.Min, &m_Config.EndSize.Max, 0.02f, 0.001f, 100);
            CurveEditorWidget::DrawCurveEditor("Size Curve", m_Config.SizeOverLifetime, 90);
            EndModule();
        }
        if (BeginModule(ParticleModule::Speed)) {
            CurveEditorWidget::DrawCurveEditor("Speed Multiplier", m_Config.SpeedOverLifetime, 90);
            EndModule();
        }
        if (BeginModule(ParticleModule::Color)) {
            CurveEditorWidget::DrawGradientEditor("Color Gradient", m_Config.ColorOverLifetime, 26);
            EndModule();
        }
        if (BeginModule(ParticleModule::Alpha)) {
            CurveEditorWidget::DrawCurveEditor("Alpha Multiplier", m_Config.AlphaOverLifetime, 90);
            EndModule();
        }
        if (BeginModule(ParticleModule::Rotation)) {
            ImGui::DragFloatRange2("Angular Velocity (rad/s)", &m_Config.AngularVelocity.Min, &m_Config.AngularVelocity.Max, 0.1f, -100, 100);
            EndModule();
        }
    }

    bool VFXStudioPanel::DrawResourcePicker(const char *label, std::string &path, bool mesh) {
        ImGui::PushID(label);
        ImGui::TextUnformatted(label);
        bool changed = false;
        auto accepts = [&](const std::filesystem::path &candidate) {
            auto extension = PathToUtf8(candidate.extension());
            std::transform(extension.begin(), extension.end(), extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return mesh ? extension == ".obj"
                        : extension == ".kiteasset" &&
                              AssetDSL::PeekAssetKindFromFile(PathToUtf8(candidate)) == AssetKind::Material;
        };
        auto assign = [&](const std::filesystem::path &candidate) {
            const auto resolved = FileSystem::ResolveAssetPath(candidate);
            if (!std::filesystem::is_regular_file(resolved) || !accepts(resolved)) {
                m_Diagnostics = {{VFXDiagnosticSeverity::Error, "RESOURCE_TYPE", label,
                                  "Choose a compatible project resource."}};
                return;
            }
            std::error_code error;
            auto relative = std::filesystem::relative(resolved, FileSystem::GetAssetDirectory(), error);
            path = !error && !relative.empty() && *relative.begin() != ".." ? PathToUtf8(relative)
                                                                            : PathToUtf8(resolved);
            changed = true;
        };
        const auto text = path.empty() ? std::string("Select resource...")
                                       : std::filesystem::path(path).filename().string();
        if (ImGui::Button(text.c_str(), ImVec2(-1, 0)))
            ImGui::OpenPopup("ResourcePicker");
        if (ImGui::BeginDragDropTarget()) {
            if (const auto *payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                const auto decoded = DecodeAssetPayload(payload->Data, payload->DataSize);
                if (decoded.Success)
                    assign(decoded.Path);
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("ResourceActions")) {
            if (ImGui::MenuItem("Clear")) {
                path.clear();
                changed = true;
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("ResourcePicker")) {
            if (ImGui::IsWindowAppearing()) {
                m_ResourceFiles.clear();
                m_ResourceSearch[0] = 0;
                std::error_code ec;
                std::filesystem::recursive_directory_iterator it(
                    FileSystem::GetAssetDirectory(),
                    std::filesystem::directory_options::skip_permission_denied, ec);
                for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
                    if (it->is_regular_file(ec) && accepts(it->path()))
                        m_ResourceFiles.push_back(it->path());
                std::sort(m_ResourceFiles.begin(), m_ResourceFiles.end());
            }
            ImGui::InputTextWithHint("##Search", "Search resources...", m_ResourceSearch,
                                     sizeof(m_ResourceSearch));
            ImGui::BeginChild("Results", ImVec2(320, 240));
            for (const auto &file : m_ResourceFiles) {
                if (!m_ResourceSearch[0] || PathToUtf8(file).find(m_ResourceSearch) != std::string::npos)
                    if (ImGui::Selectable(PathToUtf8(file.filename()).c_str())) {
                        assign(file);
                        ImGui::CloseCurrentPopup();
                    }
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }
        ImGui::PopID();
        return changed;
    }

    void VFXStudioPanel::DrawTextureFlipbookControls() {
        if (ImGuiTextFilter(m_ModuleSearch).PassFilter("Textures") && ImGui::CollapsingHeader("Textures")) {
            auto* currentStack = GetCurrentEmitterStack();
            if (currentStack) {
                ImGui::TextUnformatted("Albedo Texture");
                m_TexturePicker.TextureSlot("ParticleAlbedo", currentStack->Resources.TexturePath,
                                            currentStack->Resources.UseTexture, [&](const std::string &path) {
                                                currentStack->Resources.TexturePath = path;
                                                currentStack->Texture.reset();
                                            });
                ImGui::TextUnformatted("Normal Map");
                m_TexturePicker.TextureSlot("ParticleNormal", currentStack->Resources.NormalMapPath,
                                            currentStack->Resources.UseNormalMap, [&](const std::string &path) {
                                                currentStack->Resources.NormalMapPath = path;
                                                currentStack->NormalMap.reset();
                                            });
                ImGui::Separator();
            }

        }
        if (BeginModule(ParticleModule::TextureSheet)) {
            int rows = static_cast<int>(m_Config.TextureRows);
            int cols = static_cast<int>(m_Config.TextureCols);
            if (ImGui::DragInt("Flipbook Rows (N)", &rows, 1, 1, 16)) {
                m_Config.TextureRows = static_cast<uint32_t>(std::max(1, rows));
                m_Config.TotalFrames = m_Config.TextureRows * m_Config.TextureCols;
                SyncCurrentStackConfig();
            }
            if (ImGui::DragInt("Flipbook Columns (M)", &cols, 1, 1, 16)) {
                m_Config.TextureCols = static_cast<uint32_t>(std::max(1, cols));
                m_Config.TotalFrames = m_Config.TextureRows * m_Config.TextureCols;
                SyncCurrentStackConfig();
            }
            int frames = static_cast<int>(m_Config.TotalFrames);
            if (ImGui::DragInt("Frame Count", &frames, 1, 1, int(m_Config.TextureRows * m_Config.TextureCols)))
                m_Config.TotalFrames = std::clamp(frames, 1, int(m_Config.TextureRows * m_Config.TextureCols));
            ImGui::DragFloat("Animation Cycles", &m_Config.AnimationCycles, 0.05f, 0.001f, 100);
            if (ImGui::Checkbox("Sub-Frame Smooth Blending", &m_Config.SubFrameBlending)) {
                SyncCurrentStackConfig();
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawDynamicsAndForceFields() {
        if (BeginModule(ParticleModule::Noise)) {
            if (m_Config.CurlNoise.Enabled) {
                ImGui::DragFloat("Curl Frequency", &m_Config.CurlNoise.Frequency, 0.05f, 0.05f, 10.0f, "%.2f");
                ImGui::DragFloat("Curl Strength", &m_Config.CurlNoise.Strength, 0.1f, 0.0f, 20.0f, "%.2f m/s²");
                ImGui::DragFloat("Noise Lacunarity", &m_Config.CurlNoise.Lacunarity, 0.01f, 0.01f, 8);
                ImGui::SliderFloat("Noise Persistence", &m_Config.CurlNoise.Persistence, 0, 1);
                ImGui::DragFloat3("Noise Scroll", glm::value_ptr(m_Config.CurlNoise.ScrollSpeed), 0.01f);
                int oct = static_cast<int>(m_Config.CurlNoise.Octaves);
                if (ImGui::SliderInt("Noise Octaves", &oct, 1, 4)) {
                    m_Config.CurlNoise.Octaves = static_cast<uint32_t>(oct);
                }
            }

            EndModule();
        }
        if (BeginModule(ParticleModule::Collision)) {
            if (m_Config.Collision.Enabled) {
                const char* collisionModes[] = { "Planes & Boxes", "Floor Plane", "Scene Physics" };
                int currentMode = static_cast<int>(m_Config.Collision.CollisionMode);
                if (ImGui::Combo("Collision Mode", &currentMode, collisionModes, IM_ARRAYSIZE(collisionModes))) {
                    m_Config.Collision.CollisionMode = static_cast<ParticleCollisionMode>(currentMode);
                    SyncCurrentStackConfig();
                }

                if (m_Config.Collision.CollisionMode == ParticleCollisionMode::Floor) {
                    if (ImGui::DragFloat("Floor Height (Y)", &m_Config.Collision.FloorHeight, 0.05f, -100.0f, 100.0f, "%.2f m")) {
                        SyncCurrentStackConfig();
                    }
                    if (ImGui::Checkbox("Kill on Floor Impact", &m_Config.Collision.FloorKill)) {
                        SyncCurrentStackConfig();
                    }
                } else if (m_Config.Collision.CollisionMode == ParticleCollisionMode::ScenePhysics) {
                    ImGui::TextWrapped("%s", m_PhysicsScene ? "Scene physics queries use the current scene "
                                                              "origin; preview does not advance physics."
                                                            : "No scene physics service bound. Choose Floor "
                                                              "or Planes and Boxes for standalone preview.");
                }

                if (ImGui::SliderFloat("Restitution (Bounce)", &m_Config.Collision.Restitution, 0.0f, 1.0f, "%.2f")) {
                    SyncCurrentStackConfig();
                }
                if (ImGui::SliderFloat("Friction (Tangential)", &m_Config.Collision.Friction, 0.0f, 1.0f, "%.2f")) {
                    SyncCurrentStackConfig();
                }
                if (ImGui::DragFloat("Collision Radius Margin", &m_Config.Collision.ParticleRadius, 0.01f, 0.001f, 1.0f, "%.3f m")) {
                    SyncCurrentStackConfig();
                }
                ImGui::DragFloat("Minimum Bounce Speed", &m_Config.Collision.MinBounceSpeed, 0.01f, 0, 100);
                if (ImGui::Checkbox("Kill on Collision (Global)", &m_Config.Collision.KillOnCollision)) {
                    SyncCurrentStackConfig();
                }

                if (m_Config.Collision.CollisionMode == ParticleCollisionMode::PlanesAndBoxes) {
                    ImGui::Separator();
                    ImGui::Text("Planes (%zu):", m_Config.Collision.Planes.size());
                    ImGui::SameLine();
                    if (ImGui::Button("+ Add Plane")) {
                        m_Config.Collision.Planes.emplace_back(glm::vec3(0.0f, 1.0f, 0.0f), 0.0f);
                        SyncCurrentStackConfig();
                    }
                    for (size_t p = 0; p < m_Config.Collision.Planes.size(); ++p) {
                        ImGui::PushID(static_cast<int>(p));
                        auto& plane = m_Config.Collision.Planes[p];
                        ImGui::Text("Plane %zu", p + 1);
                        ImGui::SameLine();
                        if (ImGui::Button("Remove")) {
                            m_Config.Collision.Planes.erase(m_Config.Collision.Planes.begin() + p);
                            SyncCurrentStackConfig();
                            ImGui::PopID();
                            break;
                        }
                        if (ImGui::DragFloat3("Normal", glm::value_ptr(plane.Normal), 0.02f, -1.0f, 1.0f)) {
                            if (glm::length(plane.Normal) > 0.0001f) plane.Normal = glm::normalize(plane.Normal);
                            SyncCurrentStackConfig();
                        }
                        if (ImGui::DragFloat("Distance", &plane.Distance, 0.05f)) SyncCurrentStackConfig();
                        ImGui::SliderFloat("Plane Restitution", &plane.Restitution, 0, 1);
                        ImGui::SliderFloat("Plane Friction", &plane.Friction, 0, 1);
                        if (ImGui::Checkbox("Per-Plane Kill", &plane.KillOnCollision)) SyncCurrentStackConfig();
                        ImGui::PopID();
                    }
                }
            }

            ImGui::Spacing();
            if (m_Config.Collision.Enabled &&
                m_Config.Collision.CollisionMode == ParticleCollisionMode::PlanesAndBoxes) {
                ImGui::TextUnformatted("Collision Boxes");
                if (ImGui::Button("Add Box"))
                    m_Config.Collision.Boxes.emplace_back();
                for (size_t i = 0; i < m_Config.Collision.Boxes.size(); ++i) {
                    ImGui::PushID(("CollisionBox" + std::to_string(i)).c_str());
                    auto &box = m_Config.Collision.Boxes[i];
                    ImGui::DragFloat3("Minimum", glm::value_ptr(box.Min), 0.01f);
                    ImGui::DragFloat3("Maximum", glm::value_ptr(box.Max), 0.01f);
                    box.Max = glm::max(box.Max, box.Min + glm::vec3(0.001f));
                    ImGui::Checkbox("Contain Particles", &box.CollideInside);
                    ImGui::SliderFloat("Box Restitution", &box.Restitution, 0, 1);
                    ImGui::SliderFloat("Box Friction", &box.Friction, 0, 1);
                    ImGui::Checkbox("Kill on Box", &box.KillOnCollision);
                    bool remove = ImGui::SmallButton("Remove Box");
                    ImGui::PopID();
                    if (remove) {
                        m_Config.Collision.Boxes.erase(m_Config.Collision.Boxes.begin() + i);
                        break;
                    }
                }
            }
            EndModule();
        }
        if (BeginModule(ParticleModule::Forces)) {
            ImGui::DragFloat3("Constant Acceleration", glm::value_ptr(m_Config.ConstantAcceleration), 0.1f);
            ImGui::DragFloat3("Directional Wind", glm::value_ptr(m_Config.Wind), 0.1f, -50.0f, 50.0f, "%.1f m/s");
            ImGui::DragFloat("Thermal Buoyancy", &m_Config.Buoyancy, 0.1f, -20.0f, 20.0f, "%.1f m/s²");
            ImGui::SliderFloat("Wind Influence", &m_Config.WindInfluence, 0, 1);
            if (ImGui::Button("Add Force Field"))
                m_Config.ForceFields.emplace_back();
            for (size_t i = 0; i < m_Config.ForceFields.size(); ++i) {
                ImGui::PushID(("ForceField" + std::to_string(i)).c_str());
                auto &field = m_Config.ForceFields[i];
                const char *types[] = {"Directional Wind", "Buoyancy", "Point Attractor", "Vortex"};
                int type = static_cast<int>(field.Type);
                if (ImGui::Combo("Field Type", &type, types, 4))
                    field.Type = static_cast<ForceFieldType>(type);
                ImGui::DragFloat3("Position", glm::value_ptr(field.Position), 0.01f);
                ImGui::DragFloat3("Direction / Axis", glm::value_ptr(field.Direction), 0.01f, -1, 1);
                ImGui::DragFloat("Strength", &field.Strength, 0.1f);
                ImGui::DragFloat("Radius", &field.Radius, 0.1f, 0.001f, 10000);
                const char *falloffs[] = {"None", "Linear", "Inverse Square"};
                int falloff = static_cast<int>(field.Falloff);
                if (ImGui::Combo("Falloff", &falloff, falloffs, 3))
                    field.Falloff = static_cast<ForceFieldFalloff>(falloff);
                ImGui::DragFloat("Falloff Exponent", &field.FalloffExponent, 0.01f, 0, 10);
                if (field.Type == ForceFieldType::Vortex) {
                    ImGui::DragFloat("Radial Suction", &field.RadialSuction, 0.01f);
                    ImGui::DragFloat("Axial Lift", &field.AxialLift, 0.01f);
                }
                if (field.Type == ForceFieldType::DirectionalWind) {
                    ImGui::SliderFloat("Field Wind Influence", &field.WindInfluence, 0, 1);
                    ImGui::DragFloat("Gust Frequency", &field.GustFrequency, 0.01f, 0, 100);
                    ImGui::DragFloat("Gust Amplitude", &field.GustAmplitude, 0.01f, 0, 100);
                }
                bool remove = ImGui::SmallButton("Remove Field");
                ImGui::PopID();
                if (remove) {
                    m_Config.ForceFields.erase(m_Config.ForceFields.begin() + i);
                    break;
                }
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawSubEmittersModule() {
        if (BeginModule(ParticleModule::SubEmitters)) {
            ImGui::TextDisabled("Spawn child particle systems on particle events:");
            if (ImGui::Button("Add Link...")) ImGui::OpenPopup("Choose Child Emitter");
            if (ImGui::BeginPopup("Choose Child Emitter")) {
                bool hasCandidate = false;
                for (size_t i = 0; i < m_EmitterStacks.size(); ++i) {
                    if (i == m_SelectedStackIndex) continue;
                    hasCandidate = true;
                    if (ImGui::Selectable((m_EmitterStacks[i].Name + "##" + m_EmitterStacks[i].Id).c_str()))
                        SetSubEmitterTarget(m_Config.SubEmitters.size(), m_EmitterStacks[i].Id);
                }
                if (!hasCandidate) ImGui::TextDisabled("Add another emitter first.");
                ImGui::EndPopup();
            }

            for (size_t s = 0; s < m_Config.SubEmitters.size(); ++s) {
                ImGui::PushID(static_cast<int>(s));
                auto& sub = m_Config.SubEmitters[s];

                ImGui::Separator();
                const char* triggerNames[] = { "Birth", "Collision", "Death" };
                int currentTrig = static_cast<int>(sub.Trigger);
                if (ImGui::Combo("Event Trigger", &currentTrig, triggerNames, IM_ARRAYSIZE(triggerNames))) {
                    sub.Trigger = static_cast<SubEmitterTrigger>(currentTrig);
                    SyncCurrentStackConfig();
                }

                // Target Emitter Selection Combo
                const std::string currentTarget = sub.TargetEmitterName;
                const auto* target = m_Document.GetDefinition().FindEmitter(currentTarget);
                if (ImGui::BeginCombo("Target Emitter", target ? target->Name.c_str() : "<Missing Target>")) {
                    for (size_t i = 0; i < m_EmitterStacks.size(); ++i) {
                        if (i == m_SelectedStackIndex) continue; // Exclude self
                        const auto& targetName = m_EmitterStacks[i].Name;
                        bool isSelected = (currentTarget == m_EmitterStacks[i].Id);
                        if (ImGui::Selectable((targetName + "##" + m_EmitterStacks[i].Id).c_str(), isSelected)) {
                            // Keep the reference to this vector element valid until the rest of the row is drawn.
                            auto candidate = m_Document.GetDefinition();
                            candidate.FindEmitter(GetCurrentEmitterStack()->Id)->Config = m_Config;
                            candidate.FindEmitter(GetCurrentEmitterStack()->Id)->Config.SubEmitters[s].TargetEmitterName = m_EmitterStacks[i].Id;
                            std::vector<std::string> errors;
                            if (ValidateSubEmitterGraph(candidate, errors)) sub.TargetEmitterName = m_EmitterStacks[i].Id;
                            else {
                                m_Diagnostics.clear();
                                for (const auto& error : errors) m_Diagnostics.push_back({VFXDiagnosticSeverity::Error, "INVALID_SUB_EMITTER", "", error});
                            }
                        }
                        if (isSelected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }

                // Check for invalid target or self-reference
                auto* curStack = GetCurrentEmitterStack();
                if (curStack && sub.TargetEmitterName == curStack->Id) {
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Warning: Self-referencing sub-emitter target!");
                } else if (!sub.TargetEmitterName.empty()) {
                    bool targetExists = false;
                    for (const auto& stack : m_EmitterStacks) {
                        if (stack.Id == sub.TargetEmitterName || stack.Name == sub.TargetEmitterName) {
                            targetExists = true;
                            break;
                        }
                    }
                    if (!targetExists) {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Warning: Target emitter not found!");
                    }
                }

                int count = static_cast<int>(sub.EmitCount);
                if (ImGui::DragInt("Spawn Count", &count, 1, 1, 200)) {
                    sub.EmitCount = static_cast<uint32_t>(std::max(1, count));
                    SyncCurrentStackConfig();
                }
                if (ImGui::SliderFloat("Trigger Probability", &sub.Probability, 0.0f, 1.0f, "%.2f")) {
                    SyncCurrentStackConfig();
                }

                if (ImGui::Checkbox("Inherit Color", &sub.InheritColor)) {
                    SyncCurrentStackConfig();
                }
                ImGui::SameLine();
                if (ImGui::Checkbox("Inherit Velocity", &sub.InheritVelocity)) {
                    SyncCurrentStackConfig();
                }

                if (ImGui::SmallButton("Delete Sub-Emitter")) {
                    m_Config.SubEmitters.erase(m_Config.SubEmitters.begin() + s);
                    SyncCurrentStackConfig();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawShadingAndBillboarding() {
        if (BeginModule(ParticleModule::Renderer)) {
            const char* orientations[] = { "Spherical (Camera-Facing)", "Cylindrical (Axial-Y)", "Velocity-Aligned (Stretched)" };
            int currentOrient = static_cast<int>(m_Config.Orientation);
            if (ImGui::Combo("Orientation Mode", &currentOrient, orientations, IM_ARRAYSIZE(orientations))) {
                m_Config.Orientation = static_cast<ParticleOrientation>(currentOrient);
            }

            const char* blendModes[] = { "Additive", "Alpha Blend", "Multiply", "Cutout (Alpha Tested)" };
            int currentBlend = static_cast<int>(m_Config.BlendMode);
            if (ImGui::Combo("Blend Mode", &currentBlend, blendModes, IM_ARRAYSIZE(blendModes))) {
                m_Config.BlendMode = static_cast<ParticleBlendMode>(currentBlend);
            }

            ImGui::Checkbox("Lighting", &m_Config.LightingEnabled);
            if (m_Config.LightingEnabled) {
                ImGui::SliderFloat("Wrap Lighting", &m_Config.WrapLighting, 0, 1);
                ImGui::SliderFloat("Scattering", &m_Config.ScatteringFactor, 0, 1);
                ImGui::SliderFloat("Normal Strength", &m_Config.NormalMapStrength, 0, 2);
            }
            ImGui::Checkbox("Near Fade", &m_Config.NearFadeEnabled);
            if (m_Config.NearFadeEnabled)
                ImGui::DragFloatRange2("Near Fade Range", &m_Config.NearFadeStart, &m_Config.NearFadeEnd,
                                       0.01f, 0, 1000);
            ImGui::Checkbox("Far Fade", &m_Config.FarFadeEnabled);
            if (m_Config.FarFadeEnabled)
                ImGui::DragFloatRange2("Far Fade Range", &m_Config.FarFadeStart, &m_Config.FarFadeEnd, 0.1f,
                                       0, 10000);
            ImGui::DragFloat("Softness Distance", &m_Config.SoftnessDistance, 0.05f, 0.0f, 5.0f, "%.2f m");

            if (auto *stack = GetCurrentEmitterStack()) {
                if (DrawResourcePicker("Material", stack->Resources.MaterialPath, false))
                    m_Config.MaterialPath = stack->Resources.MaterialPath;
                const auto settings =
                    VFXMaterialBinding::Resolve(m_Config, stack->GetDefinition().Resources);
                for (const auto &diagnostic : settings.Diagnostics)
                    ImGui::TextWrapped("%s", diagnostic.Message.c_str());
            }
            EndModule();
        }
    }

    void VFXStudioPanel::DrawSceneActions() {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (m_SelectedEntity && m_SelectedEntity.HasComponent<VFXComponent>()) {
            auto& vfx = m_SelectedEntity.GetComponent<VFXComponent>();
            if (vfx.BindingMode == VFXBindingMode::Reference) {
                if (ImGui::Button("Make Unique (Detach Shared Asset)", ImVec2(-1.0f, 26.0f))) {
                    vfx.MakeUnique(m_Document.GetDefinition());
                    if (m_Scene) {
                        m_Scene->GetVFXSystem().RebuildInstance(
                            *m_Scene, static_cast<entt::entity>(m_SelectedEntity), m_PhysicsScene);
                    }
                }
            }
            if (ImGui::Button("Apply Working Copy", ImVec2(-1, 28))) ApplyToSelectedEntity();
        }
        if (m_Scene) {
            ImGui::DragFloat3("Scene Position", glm::value_ptr(m_SpawnPosition), 0.1f);
            if (ImGui::Button("Create Scene Instance", ImVec2(-1, 28))) CreateSceneInstance(m_SpawnPosition);
        }
    }

    void VFXStudioPanel::DrawShurikenInspector(float width, float height) {
        ImGui::BeginChild("VFX_Shuriken_Inspector", ImVec2(width, height), true);
        {
            if (m_EmitterStacks.empty()) {
                ImGui::TextWrapped("This effect has no emitters. Add an emitter to start authoring.");
                if (ImGui::Button("Add Emitter", ImVec2(-1, 28))) AddEmitterStack("Emitter");
                DrawSceneActions();
                ImGui::EndChild();
                return;
            }
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##ModuleSearch", "Search modules...", m_ModuleSearch, sizeof(m_ModuleSearch));
            ImGui::Checkbox("Enabled modules only", &m_EnabledModulesOnly);
            m_Document.BeginTransaction();
            ImGui::PushID(GetCurrentEmitterStack() ? GetCurrentEmitterStack()->Id.c_str() : "NoEmitter");
            DrawMainModule();
            DrawEmissionAndBurstsModule();
            DrawShapeControls();
            DrawCurvesControls();
            DrawTextureFlipbookControls();
            DrawDynamicsAndForceFields();
            DrawSubEmittersModule();
            DrawShadingAndBillboarding();
            DrawSceneActions();
            SyncCurrentStackConfig();
            ImGui::PopID();
            if (!ImGui::IsAnyItemActive())
                m_Document.CommitTransaction("Edit Emitter Modules");
        }
        ImGui::EndChild();
    }

    void VFXStudioPanel::DrawPreviewViewport(float width, float height) {
            ImGui::BeginChild("VFX_Viewport_Child", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 avail = ImGui::GetContentRegionAvail();
                avail.x = std::max(1.0f, avail.x); avail.y = std::max(1.0f, avail.y);
                const ImVec2 origin = ImGui::GetCursorScreenPos();

                uint64_t rhiTexID = 0;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid()) {
                    uint32_t reqW = (uint32_t)avail.x;
                    uint32_t reqH = (uint32_t)avail.y;
                    if (reqW > 0 && reqH > 0 && (reqW != m_ViewportWidth || reqH != m_ViewportHeight)) {
                        m_ViewportWidth = reqW;
                        m_ViewportHeight = reqH;
                        m_RHIViewport->Resize(m_ViewportWidth, m_ViewportHeight);
                    }
                    RenderPreview(avail.x, avail.y);
                    rhiTexID = m_RHIViewport->GetImTextureID();
                } else if (m_Framebuffer) {
                    uint32_t reqW = (uint32_t)avail.x;
                    uint32_t reqH = (uint32_t)avail.y;
                    if (reqW > 0 && reqH > 0 && (reqW != m_ViewportWidth || reqH != m_ViewportHeight)) {
                        m_ViewportWidth = reqW;
                        m_ViewportHeight = reqH;
                        m_Framebuffer=Framebuffer::Create({m_ViewportWidth,m_ViewportHeight,1,false});
                    }
                    RenderPreview(avail.x, avail.y);
                }

                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end(origin.x + avail.x, origin.y + avail.y);
                if (rhiTexID != 0) {
                    glm::vec2 uv0 = m_RHIViewport->GetUV0();
                    glm::vec2 uv1 = m_RHIViewport->GetUV1();
                    draw->AddImage((ImTextureID)(intptr_t)rhiTexID, origin, end, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                } else if (m_Framebuffer && m_Framebuffer->GetColorAttachmentRendererID() != 0) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_Framebuffer->GetColorAttachmentRendererID();
                    if(m_DeferredRelease)m_DeferredRelease([owner=m_Framebuffer]{});
                    draw->AddImage(texID, origin, end, ImVec2(0, 1), ImVec2(1, 0));
                } else {
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    ImVec2 p1 = ImVec2(p0.x + avail.x, p0.y + avail.y);
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    drawList->AddRectFilled(p0, p1, IM_COL32(18, 20, 24, 255));
                    drawList->AddRect(p0, p1, IM_COL32(40, 44, 52, 255));

                    const char *txt = "VFX preview renderer unavailable";
                    ImVec2 txtSize = ImGui::CalcTextSize(txt);
                    ImVec2 txtPos = ImVec2(p0.x + (avail.x - txtSize.x) * 0.5f, p0.y + 12.0f);
                    drawList->AddText(txtPos, IM_COL32(100, 200, 255, 255), txt);
                }

                // Own preview drags so ImGui does not treat the image as window background.
                // Use the same input surface for both renderers and the unavailable fallback.
                ImGui::InvisibleButton("##PreviewInput", avail, ImGuiButtonFlags_MouseButtonLeft
                    | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
                m_ViewportHovered = ImGui::IsItemHovered();
                m_ViewportFocused = ImGui::IsItemFocused();
                if (ImGui::IsItemActivated()) {
                    for (int button = 0; button < 3; ++button) {
                        if (ImGui::IsMouseClicked(button)) { m_PreviewDragButton = button; break; }
                    }
                }
                if (!ImGui::IsItemActive()) m_PreviewDragButton = -1;

                auto& io = ImGui::GetIO();
                if (m_ViewportHovered) {
                    if (io.MouseWheel != 0) m_CameraDistance = glm::clamp(m_CameraDistance * std::pow(0.9f, io.MouseWheel), 0.1f, 500.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_F) && !io.WantTextInput) FramePreview();
                }
                if (m_PreviewDragButton >= 0) {
                    if (!ImGui::IsMouseDown(m_PreviewDragButton)) m_PreviewDragButton = -1;
                    else if (m_PreviewDragButton == ImGuiMouseButton_Left) {
                        m_CameraYaw += io.MouseDelta.x * 0.5f;
                        m_CameraPitch = glm::clamp(m_CameraPitch - io.MouseDelta.y * 0.5f, -89.0f, 89.0f);
                    } else {
                        const auto camera = CreatePreviewCamera(avail.x, avail.y);
                        const auto inverseView = glm::inverse(camera.GetViewMatrix());
                        const float unitsPerPixel = 2 * m_CameraDistance * std::tan(glm::radians(27.5f)) / avail.y;
                        m_CameraTarget += (-glm::vec3(inverseView[0]) * io.MouseDelta.x + glm::vec3(inverseView[1]) * io.MouseDelta.y) * unitsPerPixel;
                    }
                }
                if (m_ShowBounds) {
                    glm::vec3 minimum, maximum;
                    if (GetPreviewBounds(minimum, maximum)) {
                        const auto matrix = CreatePreviewCamera(avail.x, avail.y).GetViewProjectionMatrix();
                        glm::vec4 corners[8];
                        for (int i = 0; i < 8; ++i) corners[i] = matrix * glm::vec4(
                            (i & 1) ? maximum.x : minimum.x, (i & 2) ? maximum.y : minimum.y,
                            (i & 4) ? maximum.z : minimum.z, 1);
                        const auto project = [&](const glm::vec4& point) {
                            return ImVec2(origin.x + (point.x / point.w + 1) * avail.x * 0.5f,
                                          origin.y + (1 - point.y / point.w) * avail.y * 0.5f);
                        };
                        for (int i = 0; i < 8; ++i) for (int bit = 1; bit <= 4; bit *= 2) {
                            const int j = i ^ bit;
                            if (i < j && corners[i].w > 0.01f && corners[j].w > 0.01f)
                                draw->AddLine(project(corners[i]), project(corners[j]), IM_COL32(100, 205, 240, 220));
                        }
                    }
                }
                draw->AddText(ImVec2(origin.x + 8, origin.y + avail.y - ImGui::GetTextLineHeight() - 6),
                              IM_COL32(180, 185, 190, 220), "LMB orbit | RMB/MMB pan | Wheel zoom | F frame");
                if (m_ShowTelemetryOverlay) {
                    DrawViewportTelemetryOverlay(draw, origin, avail);
                }
            }
            ImGui::EndChild();
    }

    std::string VFXStudioPanel::CollectDiagnosticsSummary() const {
        if (m_Diagnostics.empty()) {
            return "VFX operation failed.";
        }
        std::string combined;
        for (size_t i = 0; i < m_Diagnostics.size(); ++i) {
            if (i > 0) combined += " | ";
            combined += m_Diagnostics[i].Message;
        }
        return combined;
    }

    VFXRuntimeTelemetry VFXStudioPanel::GetPreviewTelemetry() const {
        VFXRuntimeTelemetry telemetry;
        if (m_PreviewScene) {
            telemetry = m_PreviewScene->GetVFXSystem().GetTelemetry();
        }

        uint32_t totalAlive = 0;
        uint64_t poolBytes = 0;
        VFXExecutionRoute requestedRoute = VFXExecutionRoute::Auto;
        if (const auto* activeStack = (m_SelectedStackIndex < m_EmitterStacks.size()) ? &m_EmitterStacks[m_SelectedStackIndex] : nullptr) {
            requestedRoute = activeStack->RequestedRoute;
        } else {
            const auto& emitters = m_Document.GetDefinition().Emitters;
            if (!emitters.empty()) {
                requestedRoute = emitters.front().RequestedRoute;
            }
        }
        for (const auto& stack : m_EmitterStacks) {
            if (stack.System) {
                totalAlive += stack.System->GetActiveParticleCount();
                poolBytes += static_cast<uint64_t>(stack.System->GetPool().GetCapacity()) * 128ull;
            }
        }

        telemetry.RequestedRoute = requestedRoute;
        if (!m_PreviewScene) {
            telemetry.EffectiveRoute = (requestedRoute == VFXExecutionRoute::GPU) ? VFXExecutionRoute::CPU : requestedRoute;
            if (requestedRoute == VFXExecutionRoute::GPU) {
                telemetry.EffectiveRoute = VFXExecutionRoute::CPU;
                telemetry.FallbackOrFailureReason = "Preview headless CPU evaluation";
            } else {
                telemetry.EffectiveRoute = VFXExecutionRoute::CPU;
            }
            telemetry.ActiveInstances = m_EmitterStacks.empty() ? 0u : 1u;
            telemetry.HighTierInstances = telemetry.ActiveInstances;
        }
        if (telemetry.AliveParticles < totalAlive) {
            telemetry.AliveParticles = totalAlive;
        }
        if (telemetry.CpuPoolBytes < poolBytes) {
            telemetry.CpuPoolBytes = poolBytes;
        }
        return telemetry;
    }

    void VFXStudioPanel::DrawViewportTelemetryOverlay(ImDrawList* draw, const ImVec2& origin, const ImVec2& avail) const {
        if (!draw || avail.x < 180.0f || avail.y < 80.0f) return;
        const auto telemetry = GetPreviewTelemetry();
        auto routeLabel = [](VFXExecutionRoute r) -> const char* {
            switch (r) {
                case VFXExecutionRoute::Auto: return "Auto";
                case VFXExecutionRoute::CPU:  return "CPU";
                case VFXExecutionRoute::GPU:  return "GPU";
            }
            return "CPU";
        };
        char line1[160]{};
        std::snprintf(line1, sizeof(line1), "Route: %s -> %s | Alive: %u | Dropped: %llu",
            routeLabel(telemetry.RequestedRoute), routeLabel(telemetry.EffectiveRoute),
            telemetry.AliveParticles, static_cast<unsigned long long>(telemetry.DroppedSpawns));
        char line2[160]{};
        std::snprintf(line2, sizeof(line2), "Pool: %.1f KB | Active: %u | Culled: %u",
            static_cast<double>(telemetry.CpuPoolBytes) / 1024.0,
            telemetry.ActiveInstances, telemetry.CulledInstances);

        const ImVec2 boxMin(origin.x + 8.0f, origin.y + 8.0f);
        const ImVec2 sz1 = ImGui::CalcTextSize(line1);
        const ImVec2 sz2 = ImGui::CalcTextSize(line2);
        const float boxW = std::max(sz1.x, sz2.x) + 16.0f;
        const float boxH = ImGui::GetTextLineHeight() * 2.0f + 12.0f;
        draw->AddRectFilled(boxMin, ImVec2(boxMin.x + boxW, boxMin.y + boxH), IM_COL32(14, 17, 23, 200), 4.0f);
        draw->AddRect(boxMin, ImVec2(boxMin.x + boxW, boxMin.y + boxH), IM_COL32(72, 96, 130, 180), 4.0f);
        draw->AddText(ImVec2(boxMin.x + 8.0f, boxMin.y + 4.0f), IM_COL32(220, 230, 245, 255), line1);
        draw->AddText(ImVec2(boxMin.x + 8.0f, boxMin.y + 6.0f + ImGui::GetTextLineHeight()), IM_COL32(160, 200, 230, 255), line2);
    }

    namespace {

        uint64_t GraphNodeStableUintId(std::string_view nodeId) {
            uint64_t h = 14695981039346656037ull;
            for (unsigned char c : nodeId) {
                h ^= static_cast<uint64_t>(c);
                h *= 1099511628211ull;
            }
            return h == 0ull ? 1ull : h;
        }

        const char* VFXValueTypeShortName(VFXValueType t) {
            switch (t) {
                case VFXValueType::Float: return "Float";
                case VFXValueType::Vec2:  return "Vec2";
                case VFXValueType::Vec3:  return "Vec3";
                case VFXValueType::Vec4:  return "Vec4";
                case VFXValueType::Bool:  return "Bool";
                case VFXValueType::Int:   return "Int";
            }
            return "Float";
        }

        ImU32 StageHeaderColor(const VFXGraphNode& node) {
            switch (node.Kind) {
                case VFXGraphNodeKind::SpawnContext:      return IM_COL32(72, 128, 86, 255);
                case VFXGraphNodeKind::InitializeContext: return IM_COL32(58, 114, 158, 255);
                case VFXGraphNodeKind::UpdateContext:     return IM_COL32(148, 102, 48, 255);
                case VFXGraphNodeKind::OutputContext:     return IM_COL32(132, 68, 138, 255);
                case VFXGraphNodeKind::ExposedParam:      return IM_COL32(46, 134, 118, 255);
                case VFXGraphNodeKind::CurlNoise3D:
                case VFXGraphNodeKind::JoltRaycast:       return IM_COL32(126, 76, 68, 255);
                default:                                  return IM_COL32(62, 74, 96, 255);
            }
        }

        bool IsGraphContextNode(VFXGraphNodeKind kind) {
            return kind == VFXGraphNodeKind::SpawnContext ||
                   kind == VFXGraphNodeKind::InitializeContext ||
                   kind == VFXGraphNodeKind::UpdateContext ||
                   kind == VFXGraphNodeKind::OutputContext;
        }

        VFXGraphNode MakeCatalogGraphNode(const std::string& typeId, glm::vec2 pos, const std::string* paramIdOpt) {
            VFXGraphNode n;
            n.EditorPosition = pos;
            n.Stage = VFXGraphStage::Update;
            if (typeId == "ConstantFloat") {
                n.Kind = VFXGraphNodeKind::Constant;
                n.Label = "Float";
                n.ConstantValue = VFXTypedValue::FromFloat(1.0f);
            } else if (typeId == "ConstantVec3") {
                n.Kind = VFXGraphNodeKind::Constant;
                n.Label = "Vec3";
                n.ConstantValue = VFXTypedValue::FromVec3(glm::vec3(0.0f));
            } else if (typeId == "ConstantVec4") {
                n.Kind = VFXGraphNodeKind::Constant;
                n.Label = "Color / Vec4";
                n.ConstantValue = VFXTypedValue::FromVec4(glm::vec4(1.0f));
            } else if (typeId == "ExposedParam") {
                n.Kind = VFXGraphNodeKind::ExposedParam;
                n.ParamId = paramIdOpt ? *paramIdOpt : "";
                n.Label = n.ParamId.empty() ? "Exposed Param" : n.ParamId;
                n.ConstantValue = VFXTypedValue::FromFloat(1.0f);
            } else {
                n.Kind = StringToVFXGraphNodeKind(typeId);
                n.Label = VFXGraphNodeKindToString(n.Kind);
                if (n.Kind == VFXGraphNodeKind::SpawnContext) n.Stage = VFXGraphStage::Spawn;
                else if (n.Kind == VFXGraphNodeKind::InitializeContext) n.Stage = VFXGraphStage::Initialize;
                else if (n.Kind == VFXGraphNodeKind::UpdateContext) n.Stage = VFXGraphStage::Update;
                else if (n.Kind == VFXGraphNodeKind::OutputContext) n.Stage = VFXGraphStage::Output;
            }
            return n;
        }

        std::vector<NodeCanvasCreateEntry> BuildVFXNodeCatalog(const ParticleEffectDefinition& def) {
            std::vector<NodeCanvasCreateEntry> out;
            out.push_back({"ConstantFloat", "Constant Float", "Constants", "scalar number float value"});
            out.push_back({"ConstantVec3", "Constant Vec3", "Constants", "vector 3d position velocity"});
            out.push_back({"ConstantVec4", "Constant Color / Vec4", "Constants", "color rgba vec4"});
            for (const auto& p : def.ExposedParameters) {
                NodeCanvasCreateEntry entry;
                entry.TypeID = "ExposedParam";
                entry.DisplayName = "Param: " + (p.DisplayName.empty() ? p.ParamId : p.DisplayName);
                entry.Category = "Blackboard";
                entry.Keywords = p.ParamId + " " + p.DisplayName + " parameter blackboard";
                entry.ParameterName = p.ParamId;
                out.push_back(std::move(entry));
            }
            out.push_back({"ParticleAge", "Particle Age", "Particle State", "age lifetime normalized seconds"});
            out.push_back({"ParticleRandom", "Particle Random", "Particle State", "random hash seed"});
            out.push_back({"ParticlePosition", "Particle Position", "Particle State", "pos xyz"});
            out.push_back({"ParticleVelocity", "Particle Velocity", "Particle State", "vel speed"});
            out.push_back({"ParticleSize", "Particle Size", "Particle State", "size scale"});
            out.push_back({"ParticleColor", "Particle Color", "Particle State", "color rgba"});
            out.push_back({"SimTime", "Sim Time", "Time", "time elapsed"});
            out.push_back({"DeltaTime", "Delta Time", "Time", "dt frame step"});
            out.push_back({"Add", "Add (A + B)", "Math", "add sum plus"});
            out.push_back({"Sub", "Subtract (A - B)", "Math", "sub minus"});
            out.push_back({"Mul", "Multiply (A * B)", "Math", "mul product scale"});
            out.push_back({"Div", "Divide (A / B)", "Math", "div quotient"});
            out.push_back({"Lerp", "Lerp (A, B, T)", "Math", "lerp mix blend"});
            out.push_back({"Clamp", "Clamp", "Math", "clamp saturate range"});
            out.push_back({"Sin", "Sin", "Math", "sine trig wave"});
            out.push_back({"Cos", "Cos", "Math", "cosine trig wave"});
            out.push_back({"Dot", "Dot Product", "Vector", "dot vec3"});
            out.push_back({"Cross", "Cross Product", "Vector", "cross vec3"});
            out.push_back({"Normalize", "Normalize", "Vector", "normalize unit vec3"});
            out.push_back({"Length", "Vector Length", "Vector", "length magnitude"});
            out.push_back({"VectorSplit", "Split Vec4", "Vector", "split swizzle xyzw"});
            out.push_back({"VectorCombine", "Combine Vector", "Vector", "combine make vec2 vec3 vec4"});
            out.push_back({"SampleCurve", "Sample Curve", "Sampling", "curve lut"});
            out.push_back({"SampleGradient", "Sample Gradient", "Sampling", "gradient color ramp"});
            out.push_back({"CurlNoise3D", "Curl Noise 3D", "Forces", "curl noise turbulence"});
            out.push_back({"JoltRaycast", "Jolt Raycast (CPU Only)", "Physics", "raycast jolt collision cpu"});
            return out;
        }

        const char* SubEmitterTriggerLabel(SubEmitterTrigger t) {
            switch (t) {
                case SubEmitterTrigger::Birth:     return "Birth";
                case SubEmitterTrigger::Collision: return "Collision";
                case SubEmitterTrigger::Death:     return "Death";
            }
            return "Collision";
        }

    } // namespace

    void VFXStudioPanel::RecomputeLocalGraphDiagnostics() {
        m_GraphDiagnostics.clear();
        const auto& def = m_Document.GetDefinition();
        VFXHlslGenerator::ExportPrewarmDescriptors(def, &m_GraphDiagnostics);
        const uint64_t uuid = m_Document.GetIdentityUUID();
        for (const auto& emitter : def.Emitters) {
            const auto& stored = m_GenerationStore.GetLatestDiagnostics(uuid, emitter.Id);
            for (const auto& d : stored) {
                bool dup = false;
                for (const auto& existing : m_GraphDiagnostics) {
                    if (existing.EmitterId == d.EmitterId &&
                        existing.NodeId == d.NodeId &&
                        existing.PinId == d.PinId &&
                        existing.Code == d.Code &&
                        existing.Message == d.Message) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    m_GraphDiagnostics.push_back(d);
                }
            }
        }
    }

    void VFXStudioPanel::ScheduleGraphCompileIfSemanticChanged() {
        const auto& def = m_Document.GetDefinition();
        const uint64_t semanticHash = def.ComputeSemanticHash();
        if (semanticHash == m_LastCompiledSemanticHash) {
            return;
        }
        m_LastCompiledSemanticHash = semanticHash;
        RecomputeLocalGraphDiagnostics();

        const bool nativeReady = RHI::RHIDevice::Get().IsNativeReady();
        const RHI::RHIType backend = RHI::RHIDevice::Get().GetBackend();
        VFXCompileTarget target{};
        target.Backend = backend;
        target.Format = (backend == RHI::RHIType::Vulkan)
                            ? RHI::RHIShaderFormat::SPIRV
                            : RHI::RHIShaderFormat::DXIL;
        target.Native = nativeReady;

        const uint64_t activeEpoch = RenderService::Get().GetStateEpoch();
        const uint64_t assetUuid = m_Document.GetIdentityUUID();
        const uint64_t semRev = m_Document.GetSemanticRevision();

        for (const auto& emitter : def.Emitters) {
            if (!emitter.Enabled || !emitter.VisualGraph.HasCustomExpressions()) {
                continue;
            }
            VFXRouteContext rCtx{};
            rCtx.GpuSimulationAvailable = nativeReady;
            rCtx.AllowAutoToGpu = false;
            const VFXRouteResolution res = VFXRoutePolicy::ResolveEmitter(emitter, &def, rCtx);
            if (res.ResolvedRoute != VFXExecutionRoute::GPU) {
                continue;
            }
            VFXCompiledEmitterIR ir;
            std::vector<VFXGraphDiagnostic> irDiags;
            if (!VFXEffectCompiler::CompileEmitter(def, emitter, semRev, ir, irDiags) || !ir.UsesCustomShader) {
                continue;
            }
            VFXCompileRequest req;
            req.AssetUUID = assetUuid;
            req.SemanticRevision = semRev;
            req.DeviceEpoch = activeEpoch;
            req.SessionID = m_CompileSessionID;
            req.EmitterId = emitter.Id;
            req.Target = target;
            req.EffectSnapshot = def;
            m_CompileQueue.Enqueue(std::move(req));
        }
    }

    void VFXStudioPanel::PollGraphCompileResults() {
        const uint64_t activeEpoch = RenderService::Get().GetStateEpoch();
        m_GenerationStore.OnDeviceEpochChanged(activeEpoch);

        std::vector<VFXCompileResult> results;
        if (!m_CompileQueue.PollCompleted(results)) {
            return;
        }

        const RHI::RHIPipelineLayout* simLayout = RenderService::Get().GetVFXSimulationPipelineLayout();
        bool diagnosticsChanged = false;
        for (const auto& res : results) {
            if (res.SessionID != 0ull && res.SessionID != m_CompileSessionID) {
                continue;
            }
            const bool accepted = m_GenerationStore.AcceptResult(res, activeEpoch, simLayout, &m_CompileQueue);
            if (accepted) {
                const auto ready = m_GenerationStore.GetActiveGeneration(res.AssetUUID, res.EmitterId);
                if (ready && ready->UsesCustomShader && ready->SpawnPipeline != nullptr &&
                    ready->UpdateAndCompactPipeline != nullptr) {
                    RenderService::Get().RegisterVFXCustomGeneration(ready->StructuralHash, ready);
                }
                for (auto& st : m_EmitterStacks) {
                    if (st.Id == res.EmitterId && ready) {
                        st.GpuCustomShaderKey = ready->UsesCustomShader ? ready->StructuralHash : 0ull;
                    }
                }
            }
            diagnosticsChanged = true;
        }
        if (diagnosticsChanged) {
            RecomputeLocalGraphDiagnostics();
        }
    }

    bool VFXStudioPanel::FlushPendingCompiles() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (m_CompileQueue.HasPendingWork() && std::chrono::steady_clock::now() < deadline) {
            PollGraphCompileResults();
            if (!m_CompileQueue.HasPendingWork()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        PollGraphCompileResults();
        return !m_CompileQueue.HasPendingWork();
    }

    bool VFXStudioPanel::FocusGraphNodeById(const std::string& nodeId) {
        if (nodeId.empty()) return false;
        const auto& def = m_Document.GetDefinition();
        for (size_t i = 0; i < def.Emitters.size(); ++i) {
            if (def.Emitters[i].VisualGraph.FindNode(nodeId)) {
                if (m_Document.GetSelectedEmitterId() != def.Emitters[i].Id) {
                    SelectEmitterStack(i);
                }
                m_SelectedGraphNodeId = nodeId;
                m_GraphCanvas.FocusNode(GraphNodeStableUintId(nodeId));
                return true;
            }
        }
        return false;
    }

    bool VFXStudioPanel::EnsureActiveEmitterGraph() {
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter) return false;
        const bool ok = m_Document.EnsureEmitterGraphInitialized(emitter->Id);
        if (ok) {
            SyncStacksFromDocument();
            m_GraphNeedsFrameAll = true;
        }
        return ok;
    }

    std::string VFXStudioPanel::AddGraphNodeToActiveEmitter(VFXGraphNode node) {
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter) return {};
        m_Document.EnsureEmitterGraphInitialized(emitter->Id);
        std::string created = m_Document.AddGraphNode(emitter->Id, std::move(node));
        if (!created.empty()) {
            m_SelectedGraphNodeId = created;
            SyncStacksFromDocument();
        }
        return created;
    }

    bool VFXStudioPanel::ConnectGraphPinsOnActiveEmitter(const std::string& fromNode, const std::string& fromPin,
                                                         const std::string& toNode, const std::string& toPin) {
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter) return false;
        VFXGraphLink link;
        link.FromNodeId = fromNode;
        link.FromPinId = fromPin;
        link.ToNodeId = toNode;
        link.ToPinId = toPin;
        const bool ok = m_Document.AddGraphLink(emitter->Id, link);
        if (ok) {
            SyncStacksFromDocument();
        }
        return ok;
    }

    bool VFXStudioPanel::MoveGraphNodesOnActiveEmitter(const std::vector<std::pair<std::string, glm::vec2>>& moves,
                                                       bool beginEndTransaction) {
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter || moves.empty()) return false;
        if (beginEndTransaction) {
            m_Document.BeginTransaction();
        }
        const bool ok = m_Document.MoveGraphNodes(emitter->Id, moves);
        if (ok) {
            if (const auto* updatedEmitter = m_Document.FindEmitterById(emitter->Id)) {
                for (auto& st : m_EmitterStacks) {
                    if (st.Id == updatedEmitter->Id) {
                        st.VisualGraph = updatedEmitter->VisualGraph;
                        break;
                    }
                }
            }
        }
        if (beginEndTransaction) {
            if (ok) {
                m_Document.CommitTransaction("Move Graph Nodes");
            } else {
                m_Document.CancelTransaction();
            }
        }
        return ok;
    }

    bool VFXStudioPanel::DropBlackboardParamAtGraphPos(const std::string& paramId, glm::vec2 graphPos) {
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter || paramId.empty()) return false;
        const auto& params = m_Document.GetDefinition().ExposedParameters;
        VFXTypedValue defaultVal;
        bool found = false;
        for (const auto& p : params) {
            if (p.ParamId == paramId) {
                defaultVal = p.DefaultValue;
                found = true;
                break;
            }
        }
        if (!found) return false;
        VFXGraphNode node = MakeCatalogGraphNode("ExposedParam", graphPos, &paramId);
        node.ConstantValue = defaultVal;
        return !AddGraphNodeToActiveEmitter(std::move(node)).empty();
    }

    void VFXStudioPanel::DrawStudioModeBar() {
        auto modeButton = [&](const char* label, VFXStudioMode mode) {
            const bool selected = (m_StudioMode == mode);
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatVFX);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::CatVFX);
            }
            if (ImGui::Button(label, ImVec2(0.0f, 24.0f))) {
                m_StudioMode = mode;
            }
            if (selected) {
                ImGui::PopStyleColor(2);
            }
        };

        modeButton(KITE_ICON_LAYERS " Stack", VFXStudioMode::Stack);
        ImGui::SameLine();
        modeButton("Graph", VFXStudioMode::Graph);
        ImGui::SameLine();
        modeButton("Diagnostics", VFXStudioMode::Diagnostics);
        ImGui::SameLine();
        ImGui::Checkbox("Telemetry Overlay", &m_ShowTelemetryOverlay);
        ImGui::SameLine();
        ImGui::TextDisabled("|  %s%s  |  Hash: 0x%llx",
            GetWorkspaceTitle().c_str(),
            m_Document.IsDirty() ? "*" : "",
            static_cast<unsigned long long>(m_Document.GetSemanticHash()));
    }

    void VFXStudioPanel::DrawGraphMode(float width, float height) {
        ImGui::BeginChild("VFX_Graph_Mode_View", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        const auto& def = m_Document.GetDefinition();
        const auto* emitter = m_Document.GetSelectedEmitter();
        if (!emitter && !def.Emitters.empty()) {
            m_Document.SelectEmitter(def.Emitters[0].Id);
            emitter = m_Document.GetSelectedEmitter();
        }

        // Top toolbar
        if (emitter) {
            ImGui::TextUnformatted("Emitter:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(170.0f);
            if (ImGui::BeginCombo("##GraphEmitterSelect", emitter->Name.c_str())) {
                for (size_t i = 0; i < def.Emitters.size(); ++i) {
                    const bool sel = (def.Emitters[i].Id == emitter->Id);
                    if (ImGui::Selectable(def.Emitters[i].Name.c_str(), sel)) {
                        SelectEmitterStack(i);
                        m_GraphNeedsFrameAll = true;
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            emitter = m_Document.GetSelectedEmitter();
            ImGui::SameLine();
            if (!emitter->VisualGraph.Enabled) {
                if (ImGui::Button("Convert / Enable Graph")) {
                    EnsureActiveEmitterGraph();
                    emitter = m_Document.GetSelectedEmitter();
                }
            } else {
                ImGui::SameLine();
                const char* routeNames[] = { "Auto", "CPU", "GPU" };
                int rIdx = static_cast<int>(emitter->RequestedRoute);
                ImGui::SetNextItemWidth(92.0f);
                if (ImGui::Combo("Route##GraphRoute", &rIdx, routeNames, 3)) {
                    auto nextDef = m_Document.GetDefinition();
                    for (auto& em : nextDef.Emitters) {
                        if (em.Id == emitter->Id) {
                            em.RequestedRoute = static_cast<VFXExecutionRoute>(rIdx);
                            break;
                        }
                    }
                    m_Document.ReplaceDefinition(nextDef, "Change Emitter Route");
                    SyncStacksFromDocument();
                    emitter = m_Document.GetSelectedEmitter();
                }
                ImGui::SameLine();
                if (ImGui::Button("+ Add Node")) {
                    m_GraphCanvas.OpenCreatePopupAtGraphPos(ImVec2(240.0f, 180.0f));
                }
                ImGui::SameLine();
                if (ImGui::Button("Frame All")) {
                    m_GraphNeedsFrameAll = true;
                }
            }
            ImGui::SameLine();
            if (IsGraphCompiling()) {
                ImGui::TextColored(EditorTheme::WarningAmber, "Compiling...");
            } else {
                ImGui::TextDisabled("Compiled:%llu Cache:%llu",
                    static_cast<unsigned long long>(GetGraphShaderCompileCount()),
                    static_cast<unsigned long long>(GetGraphShaderCacheHitCount()));
            }
        }
        ImGui::Separator();

        const float availH = std::max(120.0f, ImGui::GetContentRegionAvail().y);
        const float diagH = m_GraphDiagnostics.empty() ? 28.0f : std::min(110.0f, availH * 0.28f);
        const float bodyH = std::max(80.0f, availH - diagH - 6.0f);

        if (ImGui::BeginTable("VFXGraphSplit", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, bodyH))) {
            ImGui::TableSetupColumn("Blackboard", ImGuiTableColumnFlags_WidthFixed, 220.0f);
            ImGui::TableSetupColumn("Canvas", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableNextRow();

            // Left sidebar: Blackboard Parameters & Event Links
            ImGui::TableSetColumnIndex(0);
            ImGui::BeginChild("VFX_Blackboard_Pane", ImVec2(0.0f, bodyH), false);
            ImGui::TextColored(EditorTheme::CatVFX, "Blackboard");
            ImGui::SetNextItemWidth(110.0f);
            ImGui::InputTextWithHint("##BBName", "Param name", m_NewParamNameBuf, sizeof(m_NewParamNameBuf));
            ImGui::SameLine();
            const char* bbTypes[] = { "Bool", "Int", "Float", "Vec2", "Vec3", "Vec4" };
            ImGui::SetNextItemWidth(64.0f);
            ImGui::Combo("##BBType", &m_NewParamTypeIndex, bbTypes, 6);
            if (ImGui::Button("+ Add Param")) {
                std::string pName = m_NewParamNameBuf;
                if (pName.empty()) {
                    pName = "Param_" + std::to_string(def.ExposedParameters.size() + 1);
                }
                VFXExposedParameter param;
                param.ParamId = pName;
                param.DisplayName = pName;
                param.Type = static_cast<VFXValueType>(std::clamp(m_NewParamTypeIndex, 0, 5));
                if (param.Type == VFXValueType::Float) param.DefaultValue = VFXTypedValue::FromFloat(1.0f);
                else if (param.Type == VFXValueType::Vec2) param.DefaultValue = VFXTypedValue::FromVec2(glm::vec2(1.0f));
                else if (param.Type == VFXValueType::Vec3) param.DefaultValue = VFXTypedValue::FromVec3(glm::vec3(1.0f));
                else if (param.Type == VFXValueType::Vec4) param.DefaultValue = VFXTypedValue::FromVec4(glm::vec4(1.0f));
                else if (param.Type == VFXValueType::Bool) param.DefaultValue = VFXTypedValue::FromBool(true);
                else param.DefaultValue = VFXTypedValue::FromInt(1);
                if (m_Document.AddExposedParameter(param)) {
                    m_NewParamNameBuf[0] = '\0';
                    SyncStacksFromDocument();
                }
            }
            ImGui::Separator();
            const auto& curDef = m_Document.GetDefinition();
            std::string removeParamId;
            for (const auto& p : curDef.ExposedParameters) {
                ImGui::PushID(p.ParamId.c_str());
                ImGui::Selectable((p.ParamId + " (" + VFXValueTypeShortName(p.Type) + ")").c_str(), false, 0, ImVec2(148.0f, 0.0f));
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                    ImGui::SetDragDropPayload("VFX_BLACKBOARD_PARAM", p.ParamId.c_str(), p.ParamId.size() + 1);
                    ImGui::Text("Drop %s", p.ParamId.c_str());
                    ImGui::EndDragDropSource();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) {
                    removeParamId = p.ParamId;
                }
                ImGui::PopID();
            }
            if (!removeParamId.empty()) {
                m_Document.RemoveExposedParameter(removeParamId);
                SyncStacksFromDocument();
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextColored(EditorTheme::AccentBlue, "Event Links (%zu)", curDef.EventLinks.size());
            if (curDef.Emitters.size() >= 2 && ImGui::Button("+ Link First->Second")) {
                VFXEventLink link;
                link.ChannelId = "evt_" + std::to_string(curDef.EventLinks.size() + 1);
                link.SourceEmitterId = curDef.Emitters[0].Id;
                link.TargetEmitterId = curDef.Emitters[1].Id;
                link.Trigger = SubEmitterTrigger::Death;
                link.SpawnCount = 4;
                if (m_Document.AddEventLink(link)) {
                    SyncStacksFromDocument();
                }
            }
            std::string removeEventId;
            for (const auto& ev : curDef.EventLinks) {
                ImGui::PushID(ev.ChannelId.c_str());
                ImGui::BulletText("%s: %s -> %s",
                    SubEmitterTriggerLabel(ev.Trigger),
                    ev.SourceEmitterId.c_str(),
                    ev.TargetEmitterId.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) {
                    removeEventId = ev.ChannelId;
                }
                ImGui::PopID();
            }
            if (!removeEventId.empty()) {
                m_Document.RemoveEventLink(removeEventId);
                SyncStacksFromDocument();
            }
            ImGui::EndChild();

            // Center: NodeCanvasWidget host
            ImGui::TableSetColumnIndex(1);
            emitter = m_Document.GetSelectedEmitter();
            if (!emitter || !emitter->VisualGraph.Enabled) {
                ImGui::BeginChild("VFX_Graph_Disabled_Hint", ImVec2(0.0f, bodyH), false);
                ImGui::Spacing();
                ImGui::TextWrapped("Selected emitter uses legacy ModuleStack only. Click 'Convert / Enable Graph' above to author Spawn -> Initialize -> Update -> Output nodes and custom expressions.");
                if (emitter && ImGui::Button("Initialize Default Visual Graph")) {
                    EnsureActiveEmitterGraph();
                }
                ImGui::EndChild();
            } else {
                const VFXEmitterGraph graphCopy = emitter->VisualGraph;
                const std::string activeEmitterId = emitter->Id;

                std::unordered_map<std::string, uint64_t> idToU64;
                std::unordered_map<uint64_t, std::string> u64ToId;
                for (const auto& n : graphCopy.Nodes) {
                    const uint64_t uid = GraphNodeStableUintId(n.NodeId);
                    idToU64[n.NodeId] = uid;
                    u64ToId[uid] = n.NodeId;
                }

                std::unordered_map<std::string, const VFXGraphDiagnostic*> nodeErrorMap;
                for (const auto& d : m_GraphDiagnostics) {
                    if (d.EmitterId == activeEmitterId && !d.NodeId.empty() &&
                        d.Severity == VFXDiagnosticSeverity::Error) {
                        nodeErrorMap.try_emplace(d.NodeId, &d);
                    }
                }

                NodeCanvasModel model;
                model.Catalog = BuildVFXNodeCatalog(m_Document.GetDefinition());
                model.OpenCreateMenuOnWireDrop = true;

                for (const auto& n : graphCopy.Nodes) {
                    NodeCanvasNode cn;
                    cn.ID = idToU64[n.NodeId];
                    cn.Title = n.Label.empty() ? VFXGraphNodeKindToString(n.Kind) : n.Label;
                    cn.Subtitle = VFXGraphStageToString(n.Stage);
                    cn.Position = { n.EditorPosition.x, n.EditorPosition.y };
                    cn.HeaderColor = StageHeaderColor(n);
                    cn.Selected = (n.NodeId == m_SelectedGraphNodeId);
                    if (auto dIt = nodeErrorMap.find(n.NodeId); dIt != nodeErrorMap.end()) {
                        cn.HasError = true;
                        cn.DiagnosticText = dIt->second->Message;
                    }

                    VFXValueType pinTypeHint = n.ConstantValue.Type;
                    if (n.Kind == VFXGraphNodeKind::ExposedParam) {
                        for (const auto& p : m_Document.GetDefinition().ExposedParameters) {
                            if (p.ParamId == n.ParamId) {
                                pinTypeHint = p.Type;
                                break;
                            }
                        }
                    }

                    const auto pins = VFXEmitterGraph::GetNodePins(n.Kind, pinTypeHint);
                    for (const auto& pd : pins) {
                        NodeCanvasPin cp;
                        cp.Name = pd.PinId;
                        cp.TypeTag = VFXGraphPinTypeToString(pd.Type);
                        cp.Color = NodeCanvasWidget::ColorForValueTypeTag(cp.TypeTag);
                        for (const auto& l : graphCopy.Links) {
                            if (pd.IsInput && l.ToNodeId == n.NodeId && l.ToPinId == pd.PinId) {
                                cp.Connected = true;
                                break;
                            }
                            if (!pd.IsInput && l.FromNodeId == n.NodeId && l.FromPinId == pd.PinId) {
                                cp.Connected = true;
                                break;
                            }
                        }
                        if (!pd.IsInput && n.Kind == VFXGraphNodeKind::Constant) {
                            cp.EditableDefault = true;
                            cp.ComponentCount = (pinTypeHint == VFXValueType::Float) ? 1 :
                                                (pinTypeHint == VFXValueType::Vec2)  ? 2 :
                                                (pinTypeHint == VFXValueType::Vec3)  ? 3 :
                                                (pinTypeHint == VFXValueType::Vec4)  ? 4 : 0;
                            cp.DefaultValues = {
                                n.ConstantValue.VecVal.x, n.ConstantValue.VecVal.y,
                                n.ConstantValue.VecVal.z, n.ConstantValue.VecVal.w
                            };
                        }
                        if (pd.IsInput) cn.Inputs.push_back(std::move(cp));
                        else cn.Outputs.push_back(std::move(cp));
                    }
                    model.Nodes.push_back(std::move(cn));
                }

                // Stage flow spine wires (Spawn -> Initialize -> Update -> Output)
                const VFXGraphNode* spawnN = nullptr;
                const VFXGraphNode* initN = nullptr;
                const VFXGraphNode* updateN = nullptr;
                const VFXGraphNode* outN = nullptr;
                for (const auto& n : graphCopy.Nodes) {
                    if (n.Kind == VFXGraphNodeKind::SpawnContext) spawnN = &n;
                    else if (n.Kind == VFXGraphNodeKind::InitializeContext) initN = &n;
                    else if (n.Kind == VFXGraphNodeKind::UpdateContext) updateN = &n;
                    else if (n.Kind == VFXGraphNodeKind::OutputContext) outN = &n;
                }

                for (size_t i = 0; i < graphCopy.Links.size(); ++i) {
                    const auto& l = graphCopy.Links[i];
                    auto fIt = idToU64.find(l.FromNodeId);
                    auto tIt = idToU64.find(l.ToNodeId);
                    if (fIt == idToU64.end() || tIt == idToU64.end()) continue;
                    NodeCanvasWire w;
                    w.FromNodeID = fIt->second;
                    w.FromPin = l.FromPinId;
                    w.ToNodeID = tIt->second;
                    w.ToPin = l.ToPinId;
                    w.WireID = GraphNodeStableUintId(l.LinkId.empty() ? std::to_string(i) : l.LinkId);
                    w.Directed = false;
                    w.Color = IM_COL32(190, 212, 240, 230);
                    model.Wires.push_back(std::move(w));
                }

                // Visual directed EventLink indicator wire on active SpawnContext/OutputContext when linked
                for (const auto& ev : m_Document.GetDefinition().EventLinks) {
                    if (ev.SourceEmitterId == activeEmitterId && spawnN && outN) {
                        NodeCanvasWire ew;
                        ew.FromNodeID = idToU64[outN->NodeId];
                        ew.FromPin = "emissiveScale";
                        ew.ToNodeID = idToU64[spawnN->NodeId];
                        ew.ToPin = "rateScale";
                        ew.Directed = true;
                        ew.Color = IM_COL32(255, 178, 72, 220);
                        ew.Label = std::string(SubEmitterTriggerLabel(ev.Trigger)) + " -> " + ev.TargetEmitterId;
                        model.Wires.push_back(std::move(ew));
                    }
                }
                (void)initN;
                (void)updateN;

                if (m_GraphNeedsFrameAll) {
                    m_GraphCanvas.FrameAll(model, 48.0f);
                    m_GraphNeedsFrameAll = false;
                }

                bool structuralMutated = false;
                NodeCanvasCallbacks cb;
                cb.OnBeginMove = [this]() {
                    m_Document.BeginTransaction();
                };
                cb.OnMoveNodes = [this, activeEmitterId, &u64ToId](const std::vector<std::pair<uint64_t, std::array<float, 2>>>& moves) {
                    std::vector<std::pair<std::string, glm::vec2>> mapped;
                    mapped.reserve(moves.size());
                    for (const auto& m : moves) {
                        auto it = u64ToId.find(m.first);
                        if (it != u64ToId.end()) {
                            mapped.emplace_back(it->second, glm::vec2(m.second[0], m.second[1]));
                        }
                    }
                    if (!mapped.empty() && m_Document.MoveGraphNodes(activeEmitterId, mapped)) {
                        if (const auto* updatedEmitter = m_Document.FindEmitterById(activeEmitterId)) {
                            for (auto& st : m_EmitterStacks) {
                                if (st.Id == updatedEmitter->Id) {
                                    st.VisualGraph = updatedEmitter->VisualGraph;
                                    break;
                                }
                            }
                        }
                    }
                };
                cb.OnEndMove = [this](bool cancelled) {
                    if (cancelled) m_Document.CancelTransaction();
                    else m_Document.CommitTransaction("Move Graph Nodes");
                };
                cb.OnSelectionChanged = [this, &u64ToId](const std::vector<uint64_t>& ids) {
                    if (ids.empty()) {
                        m_SelectedGraphNodeId.clear();
                    } else if (auto it = u64ToId.find(ids[0]); it != u64ToId.end()) {
                        m_SelectedGraphNodeId = it->second;
                    }
                };
                cb.OnDeleteSelected = [this, activeEmitterId, &u64ToId, &graphCopy, &structuralMutated](const std::vector<uint64_t>& ids) {
                    std::vector<std::string> removeIds;
                    for (uint64_t uid : ids) {
                        auto it = u64ToId.find(uid);
                        if (it != u64ToId.end()) {
                            const VFXGraphNode* node = graphCopy.FindNode(it->second);
                            if (node && !IsGraphContextNode(node->Kind)) {
                                removeIds.push_back(it->second);
                            }
                        }
                    }
                    if (!removeIds.empty() && m_Document.RemoveGraphNodes(activeEmitterId, removeIds)) {
                        structuralMutated = true;
                    }
                };
                cb.CanConnect = [](uint64_t fromNodeID, std::string_view, uint64_t toNodeID, std::string_view, std::string* outReason) {
                    if (fromNodeID == toNodeID) {
                        if (outReason) *outReason = "Cannot connect node to itself.";
                        return false;
                    }
                    return true;
                };
                cb.OnConnect = [this, activeEmitterId, &u64ToId, &structuralMutated](
                                   uint64_t fromNodeID, std::string_view fromPin,
                                   uint64_t toNodeID, std::string_view toPin, std::string*) {
                    auto fIt = u64ToId.find(fromNodeID);
                    auto tIt = u64ToId.find(toNodeID);
                    if (fIt == u64ToId.end() || tIt == u64ToId.end()) return false;
                    VFXGraphLink link;
                    link.FromNodeId = fIt->second;
                    link.FromPinId = std::string(fromPin);
                    link.ToNodeId = tIt->second;
                    link.ToPinId = std::string(toPin);
                    if (m_Document.AddGraphLink(activeEmitterId, link)) {
                        structuralMutated = true;
                        return true;
                    }
                    return false;
                };
                cb.OnDisconnectPin = [this, activeEmitterId, &u64ToId, &structuralMutated](
                                         uint64_t nodeID, bool isOutput, std::string_view pinName) {
                    if (isOutput) return false;
                    auto it = u64ToId.find(nodeID);
                    if (it == u64ToId.end()) return false;
                    if (m_Document.RemoveGraphLinkByDestPin(activeEmitterId, it->second, std::string(pinName))) {
                        structuralMutated = true;
                        return true;
                    }
                    return false;
                };
                cb.OnDisconnectWire = [this, activeEmitterId, &u64ToId, &structuralMutated](const NodeCanvasWire& w) {
                    auto it = u64ToId.find(w.ToNodeID);
                    if (it == u64ToId.end()) return false;
                    if (m_Document.RemoveGraphLinkByDestPin(activeEmitterId, it->second, w.ToPin)) {
                        structuralMutated = true;
                        return true;
                    }
                    return false;
                };
                cb.OnBeginPinEdit = [this]() {
                    m_Document.BeginTransaction();
                };
                cb.OnEditPinDefault = [this, activeEmitterId, &u64ToId, &graphCopy, &structuralMutated](
                                          uint64_t nodeID, std::string_view, std::array<float, 4> v, int) {
                    auto it = u64ToId.find(nodeID);
                    if (it == u64ToId.end()) return;
                    const VFXGraphNode* node = graphCopy.FindNode(it->second);
                    if (!node) return;
                    VFXTypedValue nextVal = node->ConstantValue;
                    nextVal.VecVal = glm::vec4(v[0], v[1], v[2], v[3]);
                    if (m_Document.SetGraphNodeConstant(activeEmitterId, it->second, nextVal)) {
                        structuralMutated = true;
                    }
                };
                cb.OnEndPinEdit = [this, &structuralMutated](bool cancelled) {
                    if (cancelled) m_Document.CancelTransaction();
                    else m_Document.CommitTransaction("Edit Graph Node Constant");
                    structuralMutated = true;
                };
                cb.OnCreateNode = [this, activeEmitterId, &u64ToId, &structuralMutated](
                                      const NodeCanvasCreateEntry& entry,
                                      std::array<float, 2> graphPos,
                                      std::optional<NodeCanvasPendingLink> pendingLink) -> uint64_t {
                    VFXGraphNode n = MakeCatalogGraphNode(
                        entry.TypeID,
                        glm::vec2(graphPos[0], graphPos[1]),
                        entry.ParameterName.has_value() ? &(*entry.ParameterName) : nullptr);
                    if (n.Kind == VFXGraphNodeKind::ExposedParam) {
                        for (const auto& p : m_Document.GetDefinition().ExposedParameters) {
                            if (p.ParamId == n.ParamId) {
                                n.ConstantValue = p.DefaultValue;
                                break;
                            }
                        }
                    }
                    const std::string newId = m_Document.AddGraphNode(activeEmitterId, std::move(n));
                    if (newId.empty()) return 0ull;
                    m_SelectedGraphNodeId = newId;
                    if (pendingLink.has_value()) {
                        auto srcIt = u64ToId.find(pendingLink->SourceNodeID);
                        if (srcIt != u64ToId.end()) {
                            const auto createdPins = VFXEmitterGraph::GetNodePins(
                                MakeCatalogGraphNode(entry.TypeID, glm::vec2(0.0f), nullptr).Kind);
                            for (const auto& cp : createdPins) {
                                if (pendingLink->SourceIsOutput && cp.IsInput) {
                                    VFXGraphLink link;
                                    link.FromNodeId = srcIt->second;
                                    link.FromPinId = pendingLink->SourcePin;
                                    link.ToNodeId = newId;
                                    link.ToPinId = cp.PinId;
                                    m_Document.AddGraphLink(activeEmitterId, link);
                                    break;
                                }
                                if (!pendingLink->SourceIsOutput && !cp.IsInput) {
                                    VFXGraphLink link;
                                    link.FromNodeId = newId;
                                    link.FromPinId = cp.PinId;
                                    link.ToNodeId = srcIt->second;
                                    link.ToPinId = pendingLink->SourcePin;
                                    m_Document.AddGraphLink(activeEmitterId, link);
                                    break;
                                }
                            }
                        }
                    }
                    structuralMutated = true;
                    return GraphNodeStableUintId(newId);
                };
                cb.OnDropPayload = [this](std::string_view payloadType, std::string_view payloadData,
                                          std::array<float, 2> graphPos) -> uint64_t {
                    if (payloadType != "VFX_BLACKBOARD_PARAM") return 0ull;
                    const std::string paramId(payloadData);
                    if (DropBlackboardParamAtGraphPos(paramId, glm::vec2(graphPos[0], graphPos[1]))) {
                        return GraphNodeStableUintId(m_SelectedGraphNodeId);
                    }
                    return 0ull;
                };

                m_GraphCanvas.Draw("VFXGraphCanvas", model, cb);
                if (structuralMutated) {
                    SyncStacksFromDocument();
                }
            }
            ImGui::EndTable();
        }

        // Bottom diagnostics strip with click-to-focus
        ImGui::Separator();
        ImGui::BeginChild("VFX_Graph_Diagnostics_Strip", ImVec2(0.0f, diagH), false);
        if (m_GraphDiagnostics.empty()) {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "Graph Diagnostics: 0 errors, ready.");
        } else {
            for (size_t i = 0; i < m_GraphDiagnostics.size(); ++i) {
                const auto& d = m_GraphDiagnostics[i];
                ImGui::PushID(static_cast<int>(i));
                const ImVec4 col = (d.Severity == VFXDiagnosticSeverity::Error)
                                       ? ImVec4(0.95f, 0.40f, 0.35f, 1.0f)
                                       : EditorTheme::WarningAmber;
                ImGui::PushStyleColor(ImGuiCol_Text, col);
                std::string label = "[" + d.Code + "] " + d.EmitterId;
                if (!d.NodeId.empty()) label += "." + d.NodeId;
                label += ": " + d.Message;
                if (ImGui::Selectable(label.c_str(), false)) {
                    FocusGraphNodeById(d.NodeId);
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::EndChild();
    }

    void VFXStudioPanel::DrawDiagnosticsMode(float width, float height) {
        ImGui::BeginChild("VFX_Diagnostics_View", ImVec2(width, height), true);
        const auto previewTel = GetPreviewTelemetry();
        auto routeName = [](VFXExecutionRoute r) -> const char* {
            switch (r) {
                case VFXExecutionRoute::Auto: return "Auto";
                case VFXExecutionRoute::CPU:  return "CPU";
                case VFXExecutionRoute::GPU:  return "GPU";
            }
            return "CPU";
        };
        auto outputName = [](VFXOutputKind k) -> const char* {
            switch (k) {
                case VFXOutputKind::Billboard: return "Billboard";
                case VFXOutputKind::Ribbon:    return "Ribbon";
                case VFXOutputKind::Mesh:      return "Mesh";
            }
            return "Billboard";
        };

        ImGui::TextColored(EditorTheme::CatVFX, "Studio Preview Telemetry");
        ImGui::Text("Requested Route: %s  |  Effective Route: %s",
            routeName(previewTel.RequestedRoute), routeName(previewTel.EffectiveRoute));
        if (!previewTel.FallbackOrFailureReason.empty()) {
            ImGui::TextColored(EditorTheme::WarningAmber, "Route Diagnostic: %s",
                previewTel.FallbackOrFailureReason.c_str());
        }
        ImGui::Text("Active Instances: %u  |  Pooled Idle: %u  |  Culled: %u  |  Authoritative: %u",
            previewTel.ActiveInstances, previewTel.PooledIdleInstances,
            previewTel.CulledInstances, previewTel.AuthoritativeInstances);
        ImGui::Text("Alive Particles: %u  |  Spawned/Tick: %llu  |  Dropped Spawns: %llu",
            previewTel.AliveParticles,
            static_cast<unsigned long long>(previewTel.SpawnedThisTick),
            static_cast<unsigned long long>(previewTel.DroppedSpawns));
        ImGui::Text("Collision Queries: %llu (Dropped: %llu)  |  Events: %llu (Dropped: %llu)",
            static_cast<unsigned long long>(previewTel.CollisionQueriesUsed),
            static_cast<unsigned long long>(previewTel.DroppedCollisionQueries),
            static_cast<unsigned long long>(previewTel.EventsDispatched),
            static_cast<unsigned long long>(previewTel.DroppedEvents));
        ImGui::Text("CPU Tick: %.2f us  |  CPU Pool: %.1f KB  |  GPU Pool: %.1f KB  |  Steady-State Allocs: %llu",
            previewTel.CpuTickMicroseconds,
            static_cast<double>(previewTel.CpuPoolBytes) / 1024.0,
            static_cast<double>(previewTel.GpuPoolBytes) / 1024.0,
            static_cast<unsigned long long>(previewTel.CpuSteadyStateAllocs));

        if (m_Scene) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextColored(EditorTheme::AccentBlue, "Active Scene VFX Telemetry");
            const auto& sceneTel = m_Scene->GetVFXSystem().GetTelemetry();
            ImGui::Text("Scene Route: %s -> %s  |  Active: %u  |  Pooled: %u  |  Culled: %u  |  Alive: %u",
                routeName(sceneTel.RequestedRoute), routeName(sceneTel.EffectiveRoute),
                sceneTel.ActiveInstances, sceneTel.PooledIdleInstances,
                sceneTel.CulledInstances, sceneTel.AliveParticles);
            ImGui::Text("Scene Dropped Spawns: %llu  |  Dropped Instances: %llu  |  Evicted: %llu",
                static_cast<unsigned long long>(sceneTel.DroppedSpawns),
                static_cast<unsigned long long>(sceneTel.DroppedInstances),
                static_cast<unsigned long long>(sceneTel.EvictedInstances));
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextColored(EditorTheme::TextPrimary, "Per-Emitter Route & Dependency Closure");
        const auto& def = m_Document.GetDefinition();
        for (const auto& emitter : def.Emitters) {
            ImGui::BulletText("%s [%s] | Route=%s | Output=%s | MaxParticles=%u",
                emitter.Name.c_str(), emitter.Id.c_str(),
                routeName(emitter.RequestedRoute), outputName(emitter.OutputKind),
                emitter.Config.MaxParticles);
        }

        const auto deps = VFXAssetCodec::EnumerateVFXDependencies(def);
        if (!deps.empty()) {
            ImGui::Spacing();
            ImGui::Text("Enumerated Dependencies (%zu):", deps.size());
            for (const auto& dep : deps) {
                ImGui::BulletText("[%s] %s (%s)",
                    dep.Role == VFXDependencyRole::RequiredForRuntime ? "Runtime" : "EditorOnly",
                    dep.Path.empty() ? "<unnamed>" : dep.Path.c_str(),
                    dep.EmitterId.c_str());
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextColored(EditorTheme::CatVFX, "Graph Compiler & Prewarm Descriptors");
        ImGui::Text("Shader Compiles: %llu  |  Cache Hits: %llu  |  Pending: %s",
            static_cast<unsigned long long>(GetGraphShaderCompileCount()),
            static_cast<unsigned long long>(GetGraphShaderCacheHitCount()),
            IsGraphCompiling() ? "Yes" : "No");
        const auto prewarm = VFXHlslGenerator::ExportPrewarmDescriptors(def);
        for (const auto& pw : prewarm) {
            ImGui::BulletText("Emitter %s -> PrewarmKey=%s (Hash=0x%llx, Custom=%s)",
                pw.EmitterId.c_str(),
                pw.PrewarmKey.c_str(),
                static_cast<unsigned long long>(pw.StructuralHash),
                pw.RequiresCustomShader ? "Yes" : "No");
        }
        if (!m_GraphDiagnostics.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(EditorTheme::WarningAmber, "Graph Diagnostics (%zu):", m_GraphDiagnostics.size());
            for (size_t i = 0; i < m_GraphDiagnostics.size(); ++i) {
                const auto& d = m_GraphDiagnostics[i];
                ImGui::PushID(static_cast<int>(i));
                std::string label = "[" + d.Code + "] " + d.EmitterId + "." + d.NodeId + ": " + d.Message;
                if (ImGui::Selectable(label.c_str(), false) && !d.NodeId.empty()) {
                    m_StudioMode = VFXStudioMode::Graph;
                    FocusGraphNodeById(d.NodeId);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }

    void VFXStudioPanel::DrawWorkspaceBody(float width, float height) {
        if (m_StudioMode == VFXStudioMode::Graph) {
            if (width >= 900.0f) {
                if (ImGui::BeginTable("VFXGraphWorkspace", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
                    ImGui::TableSetupColumn("Graph", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                    ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); DrawGraphMode(0.0f, height);
                    ImGui::TableSetColumnIndex(1); DrawPreviewViewport(0.0f, height);
                    ImGui::EndTable();
                }
            } else {
                DrawGraphMode(0.0f, height);
            }
            return;
        }

        if (m_StudioMode == VFXStudioMode::Diagnostics) {
            if (width >= 900.0f) {
                if (ImGui::BeginTable("VFXDiagWorkspace", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
                    ImGui::TableSetupColumn("Diagnostics", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                    ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); DrawDiagnosticsMode(0.0f, height);
                    ImGui::TableSetColumnIndex(1); DrawPreviewViewport(0.0f, height);
                    ImGui::EndTable();
                }
            } else {
                DrawDiagnosticsMode(0.0f, height);
            }
            return;
        }

        if (width >= 1050.0f) {
            if (ImGui::BeginTable("VFX Workspace", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
                ImGui::TableSetupColumn("Effect", ImGuiTableColumnFlags_WidthFixed, 240.0f);
                ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("Modules", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); DrawEmitterStackColumn(0.0f, height);
                ImGui::TableSetColumnIndex(1); DrawPreviewViewport(0.0f, height);
                ImGui::TableSetColumnIndex(2); DrawShurikenInspector(0.0f, height);
                ImGui::EndTable();
            }
        } else if (ImGui::BeginTabBar("VFX Workspace Tabs")) {
            if (ImGui::BeginTabItem("Effect")) {
                DrawEmitterStackColumn(0.0f, std::max(1.0f, ImGui::GetContentRegionAvail().y));
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Preview")) {
                DrawPreviewViewport(0.0f, std::max(1.0f, ImGui::GetContentRegionAvail().y));
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Modules")) {
                DrawShurikenInspector(0.0f, std::max(1.0f, ImGui::GetContentRegionAvail().y));
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    void VFXStudioPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, const std::string& windowID) {
        m_IsOpen = true;
        m_DiscardApproved = false;
        m_ViewportHovered = false;

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(size);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
            | ImGuiWindowFlags_NoCollapse
            | ImGuiWindowFlags_NoResize
            | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoDocking
            | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoScrollbar;
        const std::string title = windowID.empty() ? "##VFXStudioWorkspace" : ("##VFXStudioWorkspace_" + windowID);
        if (ImGui::Begin(title.c_str(), nullptr, flags)) {
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                const auto& io = ImGui::GetIO();
                if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                    if (m_Document.GetFilePath().empty() || io.KeyShift) {
                        m_FileAction = 2;
                        m_RequestFileDialog = true;
                    } else {
                        SaveDocument();
                    }
                }
                if (io.KeyCtrl && !io.WantTextInput) {
                    if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
                    if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
                    if (ImGui::IsKeyPressed(ImGuiKey_N, false)) NewDocument();
                }
            }
            DrawStudioModeBar();
            ImGui::Separator();
            DrawTransportBar();
            ImGui::Separator();
            const float width = ImGui::GetContentRegionAvail().x;
            const float height = std::max(1.0f, ImGui::GetContentRegionAvail().y);
            DrawWorkspaceBody(width, height);
            DrawDocumentDialogs();
        }
        ImGui::End();
    }

    void VFXStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open && m_IsOpen) {
            FinishEmitterEdit();
            if (m_Document.IsDirty()) { *p_open = true; m_PendingAction = 3; }
        }
        if (p_open) m_IsOpen = *p_open;
        if (!m_IsOpen) return;
        m_DiscardApproved = false;

        m_ViewportHovered = false;
        ImGui::SetNextWindowSize(ImVec2(1280, 780), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(420, 360), ImVec2(FLT_MAX, FLT_MAX));
        if (ImGui::Begin("VFX Studio", &m_IsOpen, ImGuiWindowFlags_NoScrollbar)) {
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                const auto& io = ImGui::GetIO();
                if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                    if (m_Document.GetFilePath().empty() || io.KeyShift) {
                        m_FileAction = 2; m_RequestFileDialog = true;
                    } else SaveDocument();
                }
                if (io.KeyCtrl && !io.WantTextInput) {
                    if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
                    if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
                    if (ImGui::IsKeyPressed(ImGuiKey_N, false)) NewDocument();
                }
            }
            DrawStudioModeBar();
            ImGui::Separator();
            DrawTransportBar();
            ImGui::Separator();
            const float width = ImGui::GetContentRegionAvail().x;
            const float height = std::max(1.0f, ImGui::GetContentRegionAvail().y);
            DrawWorkspaceBody(width, height);
            DrawDocumentDialogs();
        }
        ImGui::End();

        if (!m_IsOpen) { FinishEmitterEdit(); m_PreviewDragButton = -1; }
        if (!m_IsOpen && m_Document.IsDirty() && !m_DiscardApproved && m_PendingAction != 3) {
            m_IsOpen = true;
            m_PendingAction = 3;
        }
        if (p_open) *p_open = m_IsOpen;
    }

}
