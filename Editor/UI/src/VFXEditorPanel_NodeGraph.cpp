#include "VFXEditorInternal.hpp"

namespace Kite {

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
                case VFXValueType::Float:    return "Float";
                case VFXValueType::Vec2:     return "Vec2";
                case VFXValueType::Vec3:     return "Vec3";
                case VFXValueType::Vec4:     return "Vec4";
                case VFXValueType::Bool:     return "Bool";
                case VFXValueType::Int:      return "Int";
                case VFXValueType::Color:    return "Color";
                case VFXValueType::Curve:    return "Curve";
                case VFXValueType::Gradient: return "Gradient";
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

        const auto acceptAllFn = [&] {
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
        };
        if (m_ImGuiLayer) {
            m_ImGuiLayer->ExecuteOnOwnerThread(acceptAllFn);
        } else {
            ImGuiLayer::ExecuteOnActiveOwnerThread(acceptAllFn);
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
            const char* bbTypes[] = { "Bool", "Int", "Float", "Vec2", "Vec3", "Vec4", "Color", "Curve", "Gradient" };
            ImGui::SetNextItemWidth(76.0f);
            ImGui::Combo("##BBType", &m_NewParamTypeIndex, bbTypes, IM_ARRAYSIZE(bbTypes));
            if (ImGui::Button("+ Add Param")) {
                std::string pName = m_NewParamNameBuf;
                if (pName.empty()) {
                    pName = "Param_" + std::to_string(def.ExposedParameters.size() + 1);
                }
                VFXExposedParameter param;
                param.ParamId = pName;
                param.DisplayName = pName;
                param.Type = static_cast<VFXValueType>(std::clamp(m_NewParamTypeIndex, 0, 8));
                if (param.Type == VFXValueType::Float) param.DefaultValue = VFXTypedValue::FromFloat(1.0f);
                else if (param.Type == VFXValueType::Vec2) param.DefaultValue = VFXTypedValue::FromVec2(glm::vec2(1.0f));
                else if (param.Type == VFXValueType::Vec3) param.DefaultValue = VFXTypedValue::FromVec3(glm::vec3(1.0f));
                else if (param.Type == VFXValueType::Vec4) param.DefaultValue = VFXTypedValue::FromVec4(glm::vec4(1.0f));
                else if (param.Type == VFXValueType::Color) param.DefaultValue = VFXTypedValue::FromColor(glm::vec4(1.0f));
                else if (param.Type == VFXValueType::Curve) param.DefaultValue = VFXTypedValue::FromCurve();
                else if (param.Type == VFXValueType::Gradient) param.DefaultValue = VFXTypedValue::FromGradient();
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
                case VFXOutputKind::Beam:      return "Beam";
                case VFXOutputKind::Decal:     return "Decal";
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
        VFXLutAtlas diagLutAtlas(128u);
        uint32_t totalLightBudget = 0u;
        uint32_t halfResCount = 0u;
        uint32_t depthCollisionCount = 0u;
        uint32_t vectorFieldCount = 0u;
        for (const auto& emitter : def.Emitters) {
            std::unordered_map<std::string, uint32_t> lutRows;
            (void)VFXEffectCompiler::CollectGraphLutAtlas(def, emitter, diagLutAtlas, &lutRows);
            if (emitter.Enabled && emitter.Config.ParticleLight.Enabled) {
                totalLightBudget += emitter.Config.ParticleLight.MaxLightsPerEmitter;
            }
            if (emitter.Enabled && emitter.Config.OffscreenResolution != VFXOffscreenResolution::Full) ++halfResCount;
            if (emitter.Enabled && emitter.Config.Collision.Enabled &&
                (emitter.Config.Collision.EnableDepthCollision ||
                 emitter.Config.Collision.CollisionMode == ParticleCollisionMode::DepthBuffer)) {
                ++depthCollisionCount;
            }
            if (emitter.Enabled && emitter.Config.VectorField.Enabled) ++vectorFieldCount;

            ImGui::BulletText("%s [%s] | Route=%s | Output=%s | MaxParticles=%u | LUTRows=%zu",
                emitter.Name.c_str(), emitter.Id.c_str(),
                routeName(emitter.RequestedRoute), outputName(emitter.OutputKind),
                emitter.Config.MaxParticles, lutRows.size());
        }
        ImGui::Text("M39 Summary: Half/Quarter-Res=%u | DepthCollision=%u | VectorFields=%u | Lights=%u/%u | LUTAtlasRows=%u",
            halfResCount, depthCollisionCount, vectorFieldCount,
            totalLightBudget, kVFXMaxParticleLightsPerFrame,
            diagLutAtlas.GetRowCount());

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


} // namespace Kite
