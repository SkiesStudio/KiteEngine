#include "VFXEditorInternal.hpp"

namespace Kite {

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
    }

    VFXStudioPanel::~VFXStudioPanel() {
        m_CompileQueue.CancelSession(m_CompileSessionID);
        m_CompileQueue.Shutdown();
        ShutdownRHI();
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

} // namespace Kite
