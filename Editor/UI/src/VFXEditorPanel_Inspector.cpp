#include "VFXEditorInternal.hpp"

namespace Kite {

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
                const char* outputKinds[] = { "Billboard", "Ribbon Strip", "Mesh Instance", "Beam Strip", "Projected Decal" };
                int currentOutput = static_cast<int>(stack->OutputKind);
                if (ImGui::Combo("Output Kind", &currentOutput, outputKinds, IM_ARRAYSIZE(outputKinds))) {
                    stack->OutputKind = static_cast<VFXOutputKind>(currentOutput);
                    SyncDocumentFromStacks();
                }
                if (stack->OutputKind == VFXOutputKind::Ribbon) {
                    if (ImGui::TreeNode("Ribbon Output Settings")) {
                        ImGui::DragFloat("Ribbon Width", &m_Config.Ribbon.Width, 0.01f, 0.005f, 20.0f);
                        ImGui::DragFloat("Min Vertex Distance", &m_Config.Ribbon.MinVertexDistance, 0.005f, 0.001f, 5.0f);
                        ImGui::DragFloat("Trail Max Lifetime", &m_Config.Ribbon.MaxLifetime, 0.05f, 0.05f, 30.0f);
                        int maxNodes = static_cast<int>(m_Config.Ribbon.MaxNodesPerTrail);
                        if (ImGui::SliderInt("Max Nodes / Trail", &maxNodes, 2, 64)) {
                            m_Config.Ribbon.MaxNodesPerTrail = static_cast<uint32_t>(maxNodes);
                        }
                        const char* uvModes[] = { "Stretch", "Wrap" };
                        int uvM = static_cast<int>(m_Config.Ribbon.UVMode);
                        if (ImGui::Combo("Ribbon UV Mode", &uvM, uvModes, IM_ARRAYSIZE(uvModes))) {
                            m_Config.Ribbon.UVMode = static_cast<VFXRibbonUVMode>(uvM);
                        }
                        const char* alignModes[] = { "CameraFacing", "Axial" };
                        int alM = static_cast<int>(m_Config.Ribbon.Alignment);
                        if (ImGui::Combo("Ribbon Alignment", &alM, alignModes, IM_ARRAYSIZE(alignModes))) {
                            m_Config.Ribbon.Alignment = static_cast<VFXRibbonAlignment>(alM);
                        }
                        ImGui::Checkbox("Taper Tail Width", &m_Config.Ribbon.TaperTailWidth);
                        ImGui::SameLine();
                        ImGui::Checkbox("Fade Tail Alpha", &m_Config.Ribbon.FadeTailAlpha);
                        ImGui::TreePop();
                    }
                } else if (stack->OutputKind == VFXOutputKind::Beam) {
                    if (ImGui::TreeNode("Beam Output Settings")) {
                        ImGui::DragFloat3("Beam Start Offset", glm::value_ptr(m_Config.Beam.StartOffset), 0.05f);
                        ImGui::DragFloat3("Beam End Offset", glm::value_ptr(m_Config.Beam.EndOffset), 0.05f);
                        int segs = static_cast<int>(m_Config.Beam.SegmentCount);
                        if (ImGui::SliderInt("Beam Segments", &segs, 2, 64)) {
                            m_Config.Beam.SegmentCount = static_cast<uint32_t>(segs);
                        }
                        ImGui::DragFloat("Beam Width", &m_Config.Beam.Width, 0.01f, 0.005f, 10.0f);
                        ImGui::DragFloat("Noise Amplitude", &m_Config.Beam.NoiseAmplitude, 0.01f, 0.0f, 10.0f);
                        ImGui::DragFloat("Noise Frequency", &m_Config.Beam.NoiseFrequency, 0.1f, 0.0f, 32.0f);
                        ImGui::DragFloat("Noise Scroll Speed", &m_Config.Beam.NoiseScrollSpeed, 0.1f, -32.0f, 32.0f);
                        const char* uvModes[] = { "Stretch", "Wrap" };
                        int uvM = static_cast<int>(m_Config.Beam.UVMode);
                        if (ImGui::Combo("Beam UV Mode", &uvM, uvModes, IM_ARRAYSIZE(uvModes))) {
                            m_Config.Beam.UVMode = static_cast<VFXRibbonUVMode>(uvM);
                        }
                        if (m_Config.Beam.UVMode == VFXRibbonUVMode::Wrap) {
                            ImGui::DragFloat("UV Tile Length", &m_Config.Beam.UVTileLength, 0.05f, 0.05f, 100.0f);
                        }
                        const char* alignModes[] = { "CameraFacing", "Axial" };
                        int alM = static_cast<int>(m_Config.Beam.Alignment);
                        if (ImGui::Combo("Beam Alignment", &alM, alignModes, IM_ARRAYSIZE(alignModes))) {
                            m_Config.Beam.Alignment = static_cast<VFXRibbonAlignment>(alM);
                        }
                        if (m_Config.Beam.Alignment == VFXRibbonAlignment::Axial) {
                            ImGui::DragFloat3("Axial Axis", glm::value_ptr(m_Config.Beam.AxialAxis), 0.02f, -1.0f, 1.0f);
                        }
                        ImGui::Checkbox("Taper Ends", &m_Config.Beam.TaperEnds);
                        ImGui::Checkbox("Use Particle Endpoints", &m_Config.Beam.UseParticleEndpoints);
                        if (m_Config.Beam.UseParticleEndpoints) {
                            int maxBeams = static_cast<int>(m_Config.Beam.MaxParticleBeams);
                            if (ImGui::SliderInt("Max Particle Beams", &maxBeams, 1, 16)) {
                                m_Config.Beam.MaxParticleBeams = static_cast<uint32_t>(maxBeams);
                            }
                        }
                        ImGui::TreePop();
                    }
                } else if (stack->OutputKind == VFXOutputKind::Decal) {
                    if (ImGui::TreeNode("Decal Output Settings")) {
                        DrawResourcePicker("Decal Material (.kiteasset)", m_Config.Decal.MaterialPath, false);
                        ImGui::DragFloat3("Decal Box Extents", glm::value_ptr(m_Config.Decal.BoxExtents), 0.05f, 0.02f, 50.0f);
                        ImGui::SliderFloat("Decal Opacity", &m_Config.Decal.Opacity, 0.0f, 1.0f);
                        ImGui::DragInt("Decal Priority", &m_Config.Decal.Priority, 1, -100, 100);
                        ImGui::DragInt("Decal Sort Order", &m_Config.Decal.SortOrder, 1, -1000, 1000);
                        ImGui::DragFloat("Fade Distance", &m_Config.Decal.FadeDistance, 0.5f, 0.0f, 500.0f);
                        ImGui::DragFloat("Fade Range", &m_Config.Decal.FadeRange, 0.25f, 0.0f, 100.0f);
                        ImGui::DragFloatRange2("Angle Fade (Start/End)", &m_Config.Decal.AngleFadeStart, &m_Config.Decal.AngleFadeEnd, 0.01f, 0.0f, 1.0f);
                        ImGui::DragFloat2("Decal UV Scale", glm::value_ptr(m_Config.Decal.UVScale), 0.05f, 0.01f, 64.0f);
                        ImGui::DragFloat2("Decal UV Offset", glm::value_ptr(m_Config.Decal.UVOffset), 0.01f, -10.0f, 10.0f);
                        ImGui::Checkbox("Align To Velocity", &m_Config.Decal.AlignToVelocity);
                        ImGui::Checkbox("Affect Static Meshes", &m_Config.Decal.AffectStaticMeshes);
                        ImGui::SameLine();
                        ImGui::Checkbox("Affect Skeletal", &m_Config.Decal.AffectSkeletalMeshes);
                        int maxDecals = static_cast<int>(m_Config.Decal.MaxDecalsPerEmitter);
                        if (ImGui::SliderInt("Max Decals / Emitter", &maxDecals, 1, 64)) {
                            m_Config.Decal.MaxDecalsPerEmitter = static_cast<uint32_t>(maxDecals);
                        }
                        ImGui::TreePop();
                    }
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
                    if (DrawResourcePicker("Emitter Mesh (.kiteasset/.skelgeom)", m_Config.Shape.MeshPath, true)) {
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
        if (ImGuiTextFilter(m_ModuleSearch).PassFilter("Curve Gradient LUT") &&
            ImGui::CollapsingHeader("Curve / Gradient LUT Preview (128-tap)")) {
            float sizeSamples[128]{};
            for (int s = 0; s < 128; ++s) {
                const float t = static_cast<float>(s) / 127.0f;
                sizeSamples[s] = (m_Config.UseSizeDistribution)
                    ? m_Config.SizeDistribution.Evaluate(t, 0.5f)
                    : m_Config.SizeOverLifetime.Evaluate(t);
            }
            ImGui::PlotLines("Baked Size LUT", sizeSamples, 128, 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(-1.0f, 44.0f));

            const ImVec2 stripPos = ImGui::GetCursorScreenPos();
            const float stripW = std::max(64.0f, ImGui::GetContentRegionAvail().x);
            const float stripH = 18.0f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const int bands = 32;
            for (int b = 0; b < bands; ++b) {
                const float t = (static_cast<float>(b) + 0.5f) / static_cast<float>(bands);
                const glm::vec4 cLin = m_Config.UseLinearColorGradient
                    ? m_Config.LinearColorGradient.EvaluateLinear(t)
                    : m_Config.ColorOverLifetime.Evaluate(t);
                auto linToSrgbCh = [](float c) -> float {
                    c = std::clamp(c, 0.0f, 1.0f);
                    return (c <= 0.0031308f) ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
                };
                const glm::vec3 srgb = m_Config.UseLinearColorGradient
                    ? glm::vec3(linToSrgbCh(cLin.r), linToSrgbCh(cLin.g), linToSrgbCh(cLin.b))
                    : glm::vec3(cLin);
                const ImU32 colU32 = ImGui::ColorConvertFloat4ToU32(ImVec4(
                    std::clamp(srgb.r, 0.0f, 1.0f),
                    std::clamp(srgb.g, 0.0f, 1.0f),
                    std::clamp(srgb.b, 0.0f, 1.0f),
                    std::clamp(cLin.a, 0.0f, 1.0f)));
                const float x0 = stripPos.x + (stripW * static_cast<float>(b)) / static_cast<float>(bands);
                const float x1 = stripPos.x + (stripW * static_cast<float>(b + 1)) / static_cast<float>(bands);
                dl->AddRectFilled(ImVec2(x0, stripPos.y), ImVec2(x1, stripPos.y + stripH), colU32);
            }
            dl->AddRect(stripPos, ImVec2(stripPos.x + stripW, stripPos.y + stripH), IM_COL32(180, 180, 180, 140));
            ImGui::Dummy(ImVec2(stripW, stripH + 4.0f));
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
                                            });
                ImGui::TextUnformatted("Normal Map");
                m_TexturePicker.TextureSlot("ParticleNormal", currentStack->Resources.NormalMapPath,
                                            currentStack->Resources.UseNormalMap, [&](const std::string &path) {
                                                currentStack->Resources.NormalMapPath = path;
                                            });
                ImGui::TextUnformatted("Optical Flow / Motion Vector Map");
                m_TexturePicker.TextureSlot("ParticleFlowMap", currentStack->Resources.FlowMapPath,
                                            currentStack->Resources.UseFlowMap, [&](const std::string &path) {
                                                currentStack->Resources.FlowMapPath = path;
                                            });
                ImGui::SliderFloat("Flow Map Distortion", &m_Config.FlowMapStrength, 0.0f, 2.0f, "%.2f");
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
                const char* collisionModes[] = { "Planes & Boxes", "Floor Plane", "Scene Physics", "Depth Buffer (GPU)" };
                int currentMode = static_cast<int>(m_Config.Collision.CollisionMode);
                if (ImGui::Combo("Collision Mode", &currentMode, collisionModes, IM_ARRAYSIZE(collisionModes))) {
                    m_Config.Collision.CollisionMode = static_cast<ParticleCollisionMode>(currentMode);
                    m_Config.Collision.EnableDepthCollision =
                        (m_Config.Collision.CollisionMode == ParticleCollisionMode::DepthBuffer);
                    SyncCurrentStackConfig();
                }

                if (m_Config.Collision.CollisionMode == ParticleCollisionMode::DepthBuffer ||
                    m_Config.Collision.EnableDepthCollision) {
                    if (ImGui::Checkbox("Depth Collision Enabled", &m_Config.Collision.EnableDepthCollision)) {
                        SyncCurrentStackConfig();
                    }
                    if (ImGui::DragFloat("Depth Thickness (m)", &m_Config.Collision.DepthThickness, 0.02f, 0.01f, 25.0f, "%.2f m")) {
                        SyncCurrentStackConfig();
                    }
                } else if (m_Config.Collision.CollisionMode == ParticleCollisionMode::Floor) {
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
            ImGui::Separator();
            ImGui::Checkbox("3D Vector Field (.fga)", &m_Config.VectorField.Enabled);
            if (m_Config.VectorField.Enabled) {
                char vfBuf[256]{};
                strncpy_s(vfBuf, m_Config.VectorField.VectorFieldPath.c_str(), sizeof(vfBuf) - 1);
                if (ImGui::InputText("Vector Field Path (.fga/.kiteasset)", vfBuf, sizeof(vfBuf))) {
                    m_Config.VectorField.VectorFieldPath = vfBuf;
                }
                ImGui::DragFloat("Field Intensity", &m_Config.VectorField.Intensity, 0.1f, -50.0f, 50.0f);
                ImGui::SliderFloat("Velocity Tightness", &m_Config.VectorField.Tightness, 0.0f, 1.0f);
                ImGui::Checkbox("Local Space Field", &m_Config.VectorField.LocalSpace);
                ImGui::SameLine();
                ImGui::Checkbox("Tiled Volume", &m_Config.VectorField.Tiled);
                ImGui::DragFloat3("Field Bounds Scale", glm::value_ptr(m_Config.VectorField.BoundsScale), 0.1f, 0.05f, 200.0f);
                ImGui::DragFloat3("Field Bounds Offset", glm::value_ptr(m_Config.VectorField.BoundsOffset), 0.1f);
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

            const char* blendModes[] = { "Additive", "Alpha Blend", "Multiply", "Cutout (Alpha Tested)", "Premultiplied Alpha" };
            int currentBlend = static_cast<int>(m_Config.BlendMode);
            if (ImGui::Combo("Blend Mode", &currentBlend, blendModes, IM_ARRAYSIZE(blendModes))) {
                m_Config.BlendMode = static_cast<ParticleBlendMode>(currentBlend);
            }

            const char* offscreenModes[] = { "Full Resolution", "Half-Res (Bilateral)", "Quarter-Res (Bilateral)" };
            int curOffscreen = static_cast<int>(m_Config.OffscreenResolution);
            if (ImGui::Combo("Render Resolution", &curOffscreen, offscreenModes, IM_ARRAYSIZE(offscreenModes))) {
                m_Config.OffscreenResolution = static_cast<VFXOffscreenResolution>(curOffscreen);
            }
            if (m_Config.OffscreenResolution != VFXOffscreenResolution::Full &&
                (m_Config.BlendMode == ParticleBlendMode::Cutout ||
                 m_Config.BlendMode == ParticleBlendMode::Multiply ||
                 (m_Config.BlendMode == ParticleBlendMode::AlphaBlend && m_Config.SoftnessDistance <= 0.0f))) {
                ImGui::TextColored(EditorTheme::WarningAmber,
                    "V003: Prefer Premultiplied Alpha / Additive or Softness > 0 for Half/Quarter-Res compositing.");
            }

            ImGui::Checkbox("Lighting", &m_Config.LightingEnabled);
            if (m_Config.LightingEnabled) {
                ImGui::SliderFloat("Wrap Lighting", &m_Config.WrapLighting, 0, 1);
                ImGui::SliderFloat("Scattering", &m_Config.ScatteringFactor, 0, 1);
                ImGui::SliderFloat("Normal Strength", &m_Config.NormalMapStrength, 0, 2);
            }
            ImGui::Checkbox("Dynamic Particle Lights", &m_Config.ParticleLight.Enabled);
            if (m_Config.ParticleLight.Enabled) {
                ImGui::SliderFloat("Light Emission Ratio", &m_Config.ParticleLight.Ratio, 0.0f, 1.0f);
                int maxLights = static_cast<int>(m_Config.ParticleLight.MaxLightsPerEmitter);
                if (ImGui::SliderInt("Max Lights / Emitter", &maxLights, 1, 16)) {
                    m_Config.ParticleLight.MaxLightsPerEmitter = static_cast<uint32_t>(maxLights);
                }
                ImGui::DragFloat("Light Range (m)", &m_Config.ParticleLight.Range, 0.1f, 0.1f, 100.0f);
                ImGui::DragFloat("Light Intensity", &m_Config.ParticleLight.Intensity, 0.25f, 0.0f, 200.0f);
                ImGui::ColorEdit3("Light Tint", glm::value_ptr(m_Config.ParticleLight.ColorTint));
                ImGui::Checkbox("Use Particle Color", &m_Config.ParticleLight.UseParticleColor);
                ImGui::SameLine();
                ImGui::Checkbox("Size Affects Range", &m_Config.ParticleLight.SizeAffectsRange);
                ImGui::Checkbox("Alpha Affects Intensity", &m_Config.ParticleLight.AlphaAffectsIntensity);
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


} // namespace Kite
