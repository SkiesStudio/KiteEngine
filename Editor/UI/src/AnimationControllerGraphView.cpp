#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::RenderControllerBlendSpace1DPlot(const StateDefinition& state) {
        const ImGuiIO& io = ImGui::GetIO();
        float minV = 0.0f;
        float maxV = 1.0f;
        if (!state.BlendPoints.empty()) {
            minV = maxV = state.BlendPoints.front().Value;
            for (const auto& bp : state.BlendPoints) {
                minV = std::min(minV, bp.Value);
                maxV = std::max(maxV, bp.Value);
            }
            if (maxV - minV < 1e-3f) {
                minV -= 0.5f;
                maxV += 0.5f;
            } else {
                const float pad = (maxV - minV) * 0.1f;
                minV -= pad;
                maxV += pad;
            }
        }

        const float paramX = (!state.BlendParameterX.empty() && m_PreviewControllerAnimator)
            ? m_PreviewControllerAnimator->GetFloat(state.BlendParameterX, 0.0f)
            : 0.0f;
        ImGui::TextDisabled("1D BlendSpace (%s = %.2f)", state.BlendParameterX.empty() ? "<unset>" : state.BlendParameterX.c_str(), paramX);

        const float w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 size(w, 46.0f);
        const ImVec2 p1(p0.x + size.x, p0.y + size.y);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(20, 24, 30, 255), 4.0f);
        dl->AddRect(p0, p1, IM_COL32(60, 68, 82, 255), 4.0f);

        const float midY = (p0.y + p1.y) * 0.5f;
        dl->AddLine(ImVec2(p0.x + 8.0f, midY), ImVec2(p1.x - 8.0f, midY), IM_COL32(90, 98, 112, 220), 2.0f);

        auto valToX = [&](float v) {
            const float f = std::clamp((v - minV) / std::max(1e-4f, maxV - minV), 0.0f, 1.0f);
            return p0.x + 8.0f + f * std::max(1.0f, size.x - 16.0f);
        };

        for (size_t i = 0; i < state.BlendPoints.size(); ++i) {
            const float x = valToX(state.BlendPoints[i].Value);
            dl->AddCircleFilled(ImVec2(x, midY), 5.0f, IM_COL32(80, 200, 255, 255));
            char bbuf[24];
            std::snprintf(bbuf, sizeof(bbuf), "%.2f", state.BlendPoints[i].Value);
            dl->AddText(ImVec2(x - 12.0f, p0.y + 3.0f), IM_COL32(190, 200, 215, 220), bbuf);
        }

        const float curX = valToX(paramX);
        dl->AddLine(ImVec2(curX, p0.y + 2.0f), ImVec2(curX, p1.y - 2.0f), IM_COL32(255, 205, 65, 255), 2.0f);

        ImGui::InvisibleButton("##BS1DPlot", size);
        if ((ImGui::IsItemHovered() || ImGui::IsItemActive()) && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !state.BlendParameterX.empty()) {
            const float f = std::clamp((io.MousePos.x - (p0.x + 8.0f)) / std::max(1.0f, size.x - 16.0f), 0.0f, 1.0f);
            SetPreviewControllerParameterFloat(state.BlendParameterX, minV + f * (maxV - minV));
        }
    }

    void AnimationStudioPanel::RenderControllerBlendSpace2DPlot(const StateDefinition& state) {
        const ImGuiIO& io = ImGui::GetIO();
        glm::vec2 minP(-1.0f, -1.0f);
        glm::vec2 maxP(1.0f, 1.0f);
        if (!state.BlendPoints.empty()) {
            minP = maxP = state.BlendPoints.front().Position;
            for (const auto& bp : state.BlendPoints) {
                minP = glm::min(minP, bp.Position);
                maxP = glm::max(maxP, bp.Position);
            }
            const glm::vec2 span = maxP - minP;
            minP.x -= (span.x < 1e-3f) ? 1.0f : span.x * 0.15f;
            maxP.x += (span.x < 1e-3f) ? 1.0f : span.x * 0.15f;
            minP.y -= (span.y < 1e-3f) ? 1.0f : span.y * 0.15f;
            maxP.y += (span.y < 1e-3f) ? 1.0f : span.y * 0.15f;
        }

        const float px = (!state.BlendParameterX.empty() && m_PreviewControllerAnimator)
            ? m_PreviewControllerAnimator->GetFloat(state.BlendParameterX, 0.0f) : 0.0f;
        const float py = (!state.BlendParameterY.empty() && m_PreviewControllerAnimator)
            ? m_PreviewControllerAnimator->GetFloat(state.BlendParameterY, 0.0f) : 0.0f;
        ImGui::TextDisabled("2D Delaunay BlendSpace (%s=%.2f, %s=%.2f)",
                            state.BlendParameterX.empty() ? "X" : state.BlendParameterX.c_str(), px,
                            state.BlendParameterY.empty() ? "Y" : state.BlendParameterY.c_str(), py);

        const float w = std::max(140.0f, ImGui::GetContentRegionAvail().x);
        const float h = 150.0f;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + w, p0.y + h);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(18, 22, 28, 255), 4.0f);
        dl->AddRect(p0, p1, IM_COL32(60, 68, 82, 255), 4.0f);

        auto toScreen = [&](glm::vec2 v) -> ImVec2 {
            const float nx = std::clamp((v.x - minP.x) / std::max(1e-4f, maxP.x - minP.x), 0.0f, 1.0f);
            const float ny = std::clamp((v.y - minP.y) / std::max(1e-4f, maxP.y - minP.y), 0.0f, 1.0f);
            return ImVec2(p0.x + nx * w, p1.y - ny * h);
        };

        // Origin crosshairs
        if (minP.x <= 0.0f && maxP.x >= 0.0f) {
            const float ox = toScreen({ 0.0f, 0.0f }).x;
            dl->AddLine(ImVec2(ox, p0.y), ImVec2(ox, p1.y), IM_COL32(55, 62, 74, 180));
        }
        if (minP.y <= 0.0f && maxP.y >= 0.0f) {
            const float oy = toScreen({ 0.0f, 0.0f }).y;
            dl->AddLine(ImVec2(p0.x, oy), ImVec2(p1.x, oy), IM_COL32(55, 62, 74, 180));
        }

        // Delaunay triangulation preview (either from compiled program or transient CPU BlendSpace2D)
        std::shared_ptr<const BlendSpace2D> bs2d;
        if (m_LastValidProgram) {
            const int32_t sIdx = m_LastValidProgram->FindStateIndex(state.Id);
            if (sIdx >= 0 && static_cast<size_t>(sIdx) < m_LastValidProgram->States.size()) {
                bs2d = m_LastValidProgram->States[sIdx].Blend2D;
            }
        }
        if (!bs2d && !state.BlendPoints.empty()) {
            auto tempBs = std::make_shared<BlendSpace2D>("PlotPreview");
            auto dummyClip = std::make_shared<AnimationClip>("Dummy", 1.0f, 30.0f);
            for (const auto& bp : state.BlendPoints) {
                tempBs->AddPoint(bp.Position, dummyClip, bp.Id);
            }
            bs2d = tempBs;
        }
        if (bs2d) {
            const auto& pts = bs2d->GetPoints();
            for (const auto& tri : bs2d->GetTriangles()) {
                if (tri.A < pts.size() && tri.B < pts.size() && tri.C < pts.size()) {
                    const ImVec2 sa = toScreen(pts[tri.A].Position);
                    const ImVec2 sb = toScreen(pts[tri.B].Position);
                    const ImVec2 sc = toScreen(pts[tri.C].Position);
                    dl->AddTriangle(sa, sb, sc, IM_COL32(72, 136, 190, 210), 1.3f);
                }
            }
            for (const auto& edge : bs2d->GetConvexHullEdges()) {
                if (edge.A < pts.size() && edge.B < pts.size()) {
                    dl->AddLine(toScreen(pts[edge.A].Position), toScreen(pts[edge.B].Position), IM_COL32(96, 185, 235, 220), 1.8f);
                }
            }
        }

        for (size_t i = 0; i < state.BlendPoints.size(); ++i) {
            const ImVec2 sp = toScreen(state.BlendPoints[i].Position);
            dl->AddCircleFilled(sp, 5.0f, IM_COL32(80, 210, 255, 255));
            dl->AddCircle(sp, 5.0f, IM_COL32(14, 16, 20, 255), 0, 1.2f);
        }

        const ImVec2 cursorPt = toScreen({ px, py });
        dl->AddCircleFilled(cursorPt, 6.0f, IM_COL32(255, 205, 65, 255));
        dl->AddCircle(cursorPt, 8.0f, IM_COL32(255, 235, 140, 220), 0, 1.5f);

        ImGui::InvisibleButton("##BS2DPlot", ImVec2(w, h));
        if ((ImGui::IsItemHovered() || ImGui::IsItemActive()) && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float nx = std::clamp((io.MousePos.x - p0.x) / std::max(1.0f, w), 0.0f, 1.0f);
            const float ny = std::clamp((p1.y - io.MousePos.y) / std::max(1.0f, h), 0.0f, 1.0f);
            if (!state.BlendParameterX.empty()) SetPreviewControllerParameterFloat(state.BlendParameterX, minP.x + nx * (maxP.x - minP.x));
            if (!state.BlendParameterY.empty()) SetPreviewControllerParameterFloat(state.BlendParameterY, minP.y + ny * (maxP.y - minP.y));
        }
    }

    void AnimationStudioPanel::RenderControllerParametersTab() {
        const auto& def = m_ControllerDoc.GetDefinition();
        ImGui::SetNextItemWidth(130.0f);
        ImGui::InputText("##NewParamName", m_NewParamNameBuf, sizeof(m_NewParamNameBuf));
        ImGui::SameLine();
        static int s_NewParamType = 0;
        const char* pTypes[] = { "Float", "Int", "Bool", "Trigger" };
        ImGui::SetNextItemWidth(80.0f);
        ImGui::Combo("##NewParamType", &s_NewParamType, pTypes, 4);
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Add##Param")) {
            ParameterDefinition p;
            p.Id = GenerateAnimationId();
            p.Name = m_NewParamNameBuf[0] ? m_NewParamNameBuf : ("Param_" + std::to_string(def.Parameters.size() + 1));
            p.Type = static_cast<AnimatorParameterType>(s_NewParamType);
            if (p.Type == AnimatorParameterType::Float) p.Default = 0.0f;
            else if (p.Type == AnimatorParameterType::Int) p.Default = int32_t(0);
            else p.Default = false;
            AddControllerParameter(p);
        }
        ImGui::Separator();

        for (size_t i = 0; i < def.Parameters.size(); ++i) {
            ParameterDefinition p = def.Parameters[i];
            ImGui::PushID(p.Id.c_str());
            const bool selected = (m_ControllerDoc.GetSelection().Kind == ControllerSelectionKind::Parameter &&
                                   m_ControllerDoc.GetSelection().SelectedId == p.Id);
            if (ImGui::Selectable((p.Name + " [" + ParamTypeLabel(p.Type) + "]").c_str(), selected, ImGuiSelectableFlags_AllowOverlap, ImVec2(ImGui::GetContentRegionAvail().x - 28.0f, 0.0f))) {
                m_ControllerDoc.SelectParameter(p.Id);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X##DelParam")) {
                RemoveControllerParameter(p.Id);
                ImGui::PopID();
                break;
            }
            if (selected) {
                char nameBuf[128]{};
                std::snprintf(nameBuf, sizeof(nameBuf), "%s", p.Name.c_str());
                if (ImGui::InputText("Name##EditP", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    p.Name = nameBuf;
                    UpdateControllerParameter(p);
                }
                if (p.Type == AnimatorParameterType::Float) {
                    float fDef = std::holds_alternative<float>(p.Default) ? std::get<float>(p.Default) : 0.0f;
                    bool mod = ImGui::DragFloat("Default##EditP", &fDef, 0.05f);
                    mod |= ImGui::DragFloat("Damping (s)##EditP", &p.DampingSeconds, 0.01f, 0.0f, 5.0f);
                    if (mod) {
                        p.Default = fDef;
                        UpdateControllerParameter(p);
                    }
                } else if (p.Type == AnimatorParameterType::Int) {
                    int iDef = std::holds_alternative<int32_t>(p.Default) ? std::get<int32_t>(p.Default) : 0;
                    if (ImGui::InputInt("Default##EditP", &iDef)) {
                        p.Default = static_cast<int32_t>(iDef);
                        UpdateControllerParameter(p);
                    }
                } else if (p.Type == AnimatorParameterType::Bool) {
                    bool bDef = std::holds_alternative<bool>(p.Default) ? std::get<bool>(p.Default) : false;
                    if (ImGui::Checkbox("Default##EditP", &bDef)) {
                        p.Default = bDef;
                        UpdateControllerParameter(p);
                    }
                }
            }
            ImGui::PopID();
        }
    }

    void AnimationStudioPanel::RenderControllerInspectorTab() {
        const auto& def = m_ControllerDoc.GetDefinition();
        const auto& sel = m_ControllerDoc.GetSelection();

        auto clipCombo = [&](const char* comboId, std::string& refInOut) -> bool {
            bool changed = false;
            const std::string preview = refInOut.empty() ? "<Select Clip>" : PathToUtf8(PathFromUtf8(refInOut).filename());
            if (ImGui::BeginCombo(comboId, preview.c_str())) {
                for (const auto& cp : m_CompatibleClipPaths) {
                    const std::string cpRef = ToPreferredAssetRef(cp);
                    const bool s = (cpRef == refInOut || PathToUtf8(cp) == refInOut);
                    if (ImGui::Selectable(PathToUtf8(cp.filename()).c_str(), s)) {
                        refInOut = cpRef;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        };

        if (sel.Kind == ControllerSelectionKind::State) {
            const StateDefinition* stPtr = def.FindState(sel.SelectedId);
            if (!stPtr) {
                ImGui::TextDisabled("Select a State node or Transition wire.");
                return;
            }
            StateDefinition st = *stPtr;
            ImGui::TextColored(EditorTheme::CatAnimation, "State: %s", st.Name.c_str());

            char sNameBuf[128]{};
            std::snprintf(sNameBuf, sizeof(sNameBuf), "%s", st.Name.c_str());
            if (ImGui::InputText("Name##CtrlSt", sNameBuf, sizeof(sNameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                st.Name = sNameBuf;
                UpdateControllerState(st);
            }

            if (def.EntryStateId == st.Id) {
                ImGui::TextColored(EditorTheme::PlayGreen, "[Entry State]");
            } else if (ImGui::SmallButton("Set as Entry State")) {
                SetControllerEntryState(st.Id);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Open in Clip Mode")) {
                OpenStateClipInClipMode(st.Id);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete State")) {
                RemoveControllerState(st.Id);
                return;
            }

            int nType = static_cast<int>(st.NodeType);
            const char* types[] = { "Clip", "BlendSpace1D", "BlendSpace2D" };
            if (ImGui::Combo("Node Type##CtrlSt", &nType, types, 3)) {
                st.NodeType = static_cast<AnimationNodeType>(nType);
                UpdateControllerState(st);
            }
            bool stChanged = false;
            stChanged |= ImGui::Checkbox("Loop##CtrlSt", &st.Loop);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80.0f);
            stChanged |= ImGui::DragFloat("Speed##CtrlSt", &st.SpeedMultiplier, 0.05f, 0.0f, 10.0f);

            if (st.NodeType == AnimationNodeType::Clip) {
                stChanged |= clipCombo("Motion Clip##CtrlSt", st.MotionAssetRef);
            } else {
                // Blend Parameters & BlendPoints + interactive 1D / 2D Plot
                auto floatParamCombo = [&](const char* lbl, std::string& paramName) {
                    if (ImGui::BeginCombo(lbl, paramName.empty() ? "<Select Float>" : paramName.c_str())) {
                        for (const auto& p : def.Parameters) {
                            if (p.Type != AnimatorParameterType::Float) continue;
                            if (ImGui::Selectable(p.Name.c_str(), paramName == p.Name)) {
                                paramName = p.Name;
                                UpdateControllerState(st);
                            }
                        }
                        ImGui::EndCombo();
                    }
                };
                floatParamCombo("Blend Param X##BS", st.BlendParameterX);
                if (st.NodeType == AnimationNodeType::BlendSpace2D) {
                    floatParamCombo("Blend Param Y##BS", st.BlendParameterY);
                    RenderControllerBlendSpace2DPlot(st);
                } else {
                    RenderControllerBlendSpace1DPlot(st);
                }

                if (ImGui::SmallButton("+ Add Blend Point")) {
                    BlendClipDefinition bp;
                    bp.Id = GenerateAnimationId();
                    bp.Value = static_cast<float>(st.BlendPoints.size());
                    bp.Position = { static_cast<float>(st.BlendPoints.size()) * 0.5f, 0.0f };
                    bp.ClipRef = !m_CompatibleClipPaths.empty() ? ToPreferredAssetRef(m_CompatibleClipPaths.front()) : st.MotionAssetRef;
                    st.BlendPoints.push_back(std::move(bp));
                    stChanged = true;
                }
                for (size_t bi = 0; bi < st.BlendPoints.size(); ++bi) {
                    ImGui::PushID(static_cast<int>(bi));
                    auto& bp = st.BlendPoints[bi];
                    if (st.NodeType == AnimationNodeType::BlendSpace1D) {
                        ImGui::SetNextItemWidth(65.0f);
                        stChanged |= ImGui::DragFloat("##BPV", &bp.Value, 0.05f);
                    } else {
                        ImGui::SetNextItemWidth(110.0f);
                        stChanged |= ImGui::DragFloat2("##BPP", glm::value_ptr(bp.Position), 0.05f);
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(120.0f);
                    stChanged |= clipCombo("##BPC", bp.ClipRef);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X##DelBP")) {
                        st.BlendPoints.erase(st.BlendPoints.begin() + static_cast<ptrdiff_t>(bi));
                        stChanged = true;
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            if (stChanged) {
                UpdateControllerState(st);
            }
            return;
        }

        if (sel.Kind == ControllerSelectionKind::Transition) {
            TransitionDefinition* trFound = nullptr;
            TransitionDefinition trCopy;
            for (const auto& t : def.Transitions) {
                if (t.Id == sel.SelectedId) { trCopy = t; trFound = &trCopy; break; }
            }
            if (!trFound) {
                ImGui::TextDisabled("Select a State node or Transition wire.");
                return;
            }
            const auto* fromSt = def.FindState(trCopy.FromState);
            const auto* toSt = def.FindState(trCopy.ToState);
            ImGui::TextColored(EditorTheme::CatAnimation, "Transition: %s -> %s",
                               trCopy.IsAnyState ? "AnyState" : (fromSt ? fromSt->Name.c_str() : "?"),
                               toSt ? toSt->Name.c_str() : "?");
            if (ImGui::SmallButton("Delete Transition")) {
                RemoveControllerTransition(trCopy.Id);
                return;
            }
            ImGui::Separator();

            bool mod = false;
            int bMode = static_cast<int>(trCopy.BlendMode);
            const char* bModes[] = { "Crossfade", "Inertialize" };
            if (ImGui::Combo("Blend Mode##CtrlTr", &bMode, bModes, 2)) {
                trCopy.BlendMode = static_cast<TransitionBlendMode>(bMode);
                mod = true;
            }
            mod |= ImGui::DragFloat("Duration (s)##CtrlTr", &trCopy.CrossfadeSeconds, 0.02f, 0.0f, 5.0f, "%.2f");
            mod |= ImGui::InputInt("Priority##CtrlTr", &trCopy.Priority);
            mod |= ImGui::Checkbox("AnyState##CtrlTr", &trCopy.IsAnyState);
            ImGui::SameLine();
            mod |= ImGui::Checkbox("Allow Interruption##CtrlTr", &trCopy.AllowInterruption);
            if (trCopy.IsAnyState) {
                mod |= ImGui::Checkbox("Can Transition To Self##CtrlTr", &trCopy.CanTransitionToSelf);
            }
            mod |= ImGui::Checkbox("Has Exit Time##CtrlTr", &trCopy.HasExitTime);
            if (trCopy.HasExitTime) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(75.0f);
                mod |= ImGui::SliderFloat("ExitPhase##CtrlTr", &trCopy.ExitPhase, 0.0f, 1.0f, "%.2f");
            }

            // OR-of-AND ConditionGroups authoring
            ImGui::Separator();
            ImGui::Text("Condition Groups (OR of AND):");
            ImGui::SameLine();
            if (ImGui::SmallButton("+ OR Group") && !def.Parameters.empty()) {
                ConditionGroupDefinition grp;
                ConditionDefinition c;
                c.Parameter = def.Parameters.front().Id;
                c.Operator = (def.Parameters.front().Type == AnimatorParameterType::Trigger)
                    ? ConditionOperator::Triggered : ConditionOperator::Greater;
                c.Operand = 0.5f;
                grp.Conditions.push_back(std::move(c));
                trCopy.ConditionGroups.push_back(std::move(grp));
                mod = true;
            }

            for (size_t gi = 0; gi < trCopy.ConditionGroups.size(); ++gi) {
                ImGui::PushID(static_cast<int>(gi));
                if (gi > 0) ImGui::TextDisabled("--- OR ---");
                auto& grp = trCopy.ConditionGroups[gi];
                ImGui::Text("Group #%zu", gi + 1);
                ImGui::SameLine();
                if (ImGui::SmallButton("+ AND Cond") && !def.Parameters.empty()) {
                    ConditionDefinition c;
                    c.Parameter = def.Parameters.front().Id;
                    c.Operator = ConditionOperator::AlwaysTrue;
                    grp.Conditions.push_back(std::move(c));
                    mod = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Remove Group")) {
                    trCopy.ConditionGroups.erase(trCopy.ConditionGroups.begin() + static_cast<ptrdiff_t>(gi));
                    mod = true;
                    ImGui::PopID();
                    break;
                }

                for (size_t ci = 0; ci < grp.Conditions.size(); ++ci) {
                    ImGui::PushID(static_cast<int>(ci));
                    auto& cond = grp.Conditions[ci];
                    const auto* pDef = def.FindParameter(cond.Parameter);
                    if (!pDef) pDef = def.FindParameterByName(cond.Parameter);
                    ImGui::SetNextItemWidth(90.0f);
                    if (ImGui::BeginCombo("##CondP", pDef ? pDef->Name.c_str() : "<Param>")) {
                        for (const auto& p : def.Parameters) {
                            if (ImGui::Selectable(p.Name.c_str(), p.Id == cond.Parameter)) {
                                cond.Parameter = p.Id;
                                mod = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(76.0f);
                    if (ImGui::BeginCombo("##CondOp", ConditionOpLabel(cond.Operator))) {
                        for (int opi = 0; opi <= static_cast<int>(ConditionOperator::Triggered); ++opi) {
                            const auto op = static_cast<ConditionOperator>(opi);
                            if (ImGui::Selectable(ConditionOpLabel(op), cond.Operator == op)) {
                                cond.Operator = op;
                                mod = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                    if (pDef && (pDef->Type == AnimatorParameterType::Float || pDef->Type == AnimatorParameterType::Int)) {
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(65.0f);
                        if (pDef->Type == AnimatorParameterType::Float) {
                            float val = std::holds_alternative<float>(cond.Operand) ? std::get<float>(cond.Operand) : 0.0f;
                            if (ImGui::DragFloat("##CondVal", &val, 0.05f)) {
                                cond.Operand = val;
                                mod = true;
                            }
                        } else {
                            int val = std::holds_alternative<int32_t>(cond.Operand) ? std::get<int32_t>(cond.Operand) : 0;
                            if (ImGui::InputInt("##CondValI", &val)) {
                                cond.Operand = static_cast<int32_t>(val);
                                mod = true;
                            }
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X##DelC")) {
                        grp.Conditions.erase(grp.Conditions.begin() + static_cast<ptrdiff_t>(ci));
                        mod = true;
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
                ImGui::PopID();
            }

            if (mod) {
                UpdateControllerTransition(trCopy);
            }
            return;
        }

        ImGui::TextDisabled("Click any State node or Transition wire in the FSM Graph to edit.");
    }

    void AnimationStudioPanel::RenderControllerMasksTab() {
        const auto& def = m_ControllerDoc.GetDefinition();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::InputText("##NewMaskName", m_NewMaskNameBuf, sizeof(m_NewMaskNameBuf));
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Mask")) {
            AvatarMaskDefinition m;
            m.Id = GenerateAnimationId();
            m.Name = m_NewMaskNameBuf[0] ? m_NewMaskNameBuf : ("Mask_" + std::to_string(def.Masks.size() + 1));
            m.DefaultIncluded = false;
            AddControllerMask(m);
        }
        ImGui::Separator();

        for (const auto& m : def.Masks) {
            const bool sel = (m.Id == m_SelectedMaskId);
            if (ImGui::Selectable((m.Name + "##M_" + m.Id).c_str(), sel)) {
                m_SelectedMaskId = m.Id;
            }
        }

        const AvatarMaskDefinition* curPtr = m_SelectedMaskId.empty() ? nullptr : def.FindMask(m_SelectedMaskId);
        if (!curPtr && !def.Masks.empty()) {
            curPtr = &def.Masks.front();
            m_SelectedMaskId = curPtr->Id;
        }
        if (!curPtr) return;

        AvatarMaskDefinition cur = *curPtr;
        ImGui::Separator();
        if (ImGui::SmallButton("Delete Selected Mask")) {
            RemoveControllerMask(cur.Id);
            return;
        }
        bool changed = ImGui::Checkbox("Default Included##MaskDef", &cur.DefaultIncluded);
        if (m_Skeleton) {
            ImGui::TextDisabled("Joint Checklist (%zu bones):", m_Skeleton->GetBoneCount());
            ImGui::BeginChild("##MaskJointList", ImVec2(0.0f, 180.0f), true);
            for (const auto& bone : m_Skeleton->GetBones()) {
                auto it = std::find_if(cur.BoneWeights.begin(), cur.BoneWeights.end(),
                    [&](const AvatarMaskWeight& bw) { return bw.BoneName == bone.Name; });
                bool included = (it != cur.BoneWeights.end()) ? (it->Weight > 0.5f) : cur.DefaultIncluded;
                if (ImGui::Checkbox(bone.Name.c_str(), &included)) {
                    if (it != cur.BoneWeights.end()) {
                        it->Weight = included ? 1.0f : 0.0f;
                    } else {
                        cur.BoneWeights.push_back({ bone.Name, included ? 1.0f : 0.0f });
                    }
                    changed = true;
                }
            }
            ImGui::EndChild();
        }
        if (changed) {
            UpdateControllerMask(cur);
        }
    }

    void AnimationStudioPanel::RenderControllerLayersTab() {
        const auto& def = m_ControllerDoc.GetDefinition();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::InputText("##NewLayerName", m_NewLayerNameBuf, sizeof(m_NewLayerNameBuf));
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Layer")) {
            AnimationLayerDefinition l;
            l.Id = GenerateAnimationId();
            l.Name = m_NewLayerNameBuf[0] ? m_NewLayerNameBuf : ("Layer_" + std::to_string(def.Layers.size() + 1));
            l.Mode = AnimationLayerMode::Override;
            l.DefaultWeight = 1.0f;
            if (!m_CompatibleClipPaths.empty()) l.ClipRef = ToPreferredAssetRef(m_CompatibleClipPaths.front());
            AddControllerLayer(l);
        }
        ImGui::Separator();

        for (size_t i = 0; i < def.Layers.size(); ++i) {
            const auto& l = def.Layers[i];
            ImGui::PushID(l.Id.c_str());
            if (ImGui::Selectable((std::to_string(i) + ": " + l.Name + " [" + LayerModeLabel(l.Mode) + "]").c_str(), l.Id == m_SelectedLayerId, ImGuiSelectableFlags_AllowOverlap, ImVec2(ImGui::GetContentRegionAvail().x - 64.0f, 0.0f))) {
                m_SelectedLayerId = l.Id;
            }
            ImGui::SameLine();
            if (i > 0 && ImGui::SmallButton("^")) { ReorderControllerLayers(i, i - 1); ImGui::PopID(); return; }
            ImGui::SameLine();
            if (i + 1 < def.Layers.size() && ImGui::SmallButton("v")) { ReorderControllerLayers(i, i + 1); ImGui::PopID(); return; }
            ImGui::PopID();
        }

        const AnimationLayerDefinition* curPtr = m_SelectedLayerId.empty() ? nullptr : def.FindLayer(m_SelectedLayerId);
        if (!curPtr && !def.Layers.empty()) {
            curPtr = &def.Layers.front();
            m_SelectedLayerId = curPtr->Id;
        }
        if (!curPtr) return;

        AnimationLayerDefinition l = *curPtr;
        ImGui::Separator();
        if (ImGui::SmallButton("Delete Layer")) {
            RemoveControllerLayer(l.Id);
            return;
        }
        bool mod = false;
        int lMode = static_cast<int>(l.Mode);
        const char* lModes[] = { "Override", "Additive" };
        if (ImGui::Combo("Blend Mode##Layer", &lMode, lModes, 2)) {
            l.Mode = static_cast<AnimationLayerMode>(lMode);
            mod = true;
        }
        mod |= ImGui::SliderFloat("Default Weight##Layer", &l.DefaultWeight, 0.0f, 1.0f, "%.2f");
        if (ImGui::BeginCombo("Weight Parameter##Layer", l.WeightParameter.empty() ? "<Fixed Default>" : l.WeightParameter.c_str())) {
            if (ImGui::Selectable("<Fixed Default>", l.WeightParameter.empty())) {
                l.WeightParameter.clear();
                mod = true;
            }
            for (const auto& p : def.Parameters) {
                if (p.Type != AnimatorParameterType::Float) continue;
                if (ImGui::Selectable(p.Name.c_str(), l.WeightParameter == p.Name)) {
                    l.WeightParameter = p.Name;
                    mod = true;
                }
            }
            ImGui::EndCombo();
        }
        const auto* maskDef = l.MaskId.empty() ? nullptr : def.FindMask(l.MaskId);
        if (ImGui::BeginCombo("AvatarMask##Layer", maskDef ? maskDef->Name.c_str() : "<Whole Body>")) {
            if (ImGui::Selectable("<Whole Body>", l.MaskId.empty())) {
                l.MaskId.clear();
                mod = true;
            }
            for (const auto& m : def.Masks) {
                if (ImGui::Selectable(m.Name.c_str(), l.MaskId == m.Id)) {
                    l.MaskId = m.Id;
                    mod = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginCombo("Clip##Layer", l.ClipRef.empty() ? "<None>" : PathToUtf8(PathFromUtf8(l.ClipRef).filename()).c_str())) {
            for (const auto& cp : m_CompatibleClipPaths) {
                const std::string ref = ToPreferredAssetRef(cp);
                if (ImGui::Selectable(PathToUtf8(cp.filename()).c_str(), ref == l.ClipRef)) {
                    l.ClipRef = ref;
                    mod = true;
                }
            }
            ImGui::EndCombo();
        }
        if (l.Mode == AnimationLayerMode::Additive) {
            if (ImGui::BeginCombo("Reference Clip##Layer", l.ReferencePoseClipRef.empty() ? "<Rig Bind Pose>" : PathToUtf8(PathFromUtf8(l.ReferencePoseClipRef).filename()).c_str())) {
                if (ImGui::Selectable("<Rig Bind Pose>", l.ReferencePoseClipRef.empty())) {
                    l.ReferencePoseClipRef.clear();
                    mod = true;
                }
                for (const auto& cp : m_CompatibleClipPaths) {
                    const std::string ref = ToPreferredAssetRef(cp);
                    if (ImGui::Selectable(PathToUtf8(cp.filename()).c_str(), ref == l.ReferencePoseClipRef)) {
                        l.ReferencePoseClipRef = ref;
                        mod = true;
                    }
                }
                ImGui::EndCombo();
            }
        }
        int maxLod = static_cast<int>(l.MaxLOD);
        if (ImGui::SliderInt("MaxLOD (Prune > MaxLOD)##Layer", &maxLod, 0, 255)) {
            l.MaxLOD = static_cast<uint8_t>(std::clamp(maxLod, 0, 255));
            mod = true;
        }
        if (mod) {
            UpdateControllerLayer(l);
        }
    }

    void AnimationStudioPanel::RenderControllerActionsTab() {
        const auto& def = m_ControllerDoc.GetDefinition();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::InputText("##NewActName", m_NewActionNameBuf, sizeof(m_NewActionNameBuf));
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Action")) {
            OneShotActionDefinition a;
            a.Id = GenerateAnimationId();
            a.Name = m_NewActionNameBuf[0] ? m_NewActionNameBuf : ("Action_" + std::to_string(def.Actions.size() + 1));
            a.FadeMode = TransitionBlendMode::Inertialize;
            if (!m_CompatibleClipPaths.empty()) a.ClipRef = ToPreferredAssetRef(m_CompatibleClipPaths.front());
            AddControllerAction(a);
        }
        ImGui::Separator();

        for (const auto& a : def.Actions) {
            if (ImGui::Selectable((a.Name + " [" + BlendModeLabel(a.FadeMode) + "]").c_str(), a.Id == m_SelectedActionId)) {
                m_SelectedActionId = a.Id;
            }
        }

        const OneShotActionDefinition* curPtr = m_SelectedActionId.empty() ? nullptr : def.FindAction(m_SelectedActionId);
        if (!curPtr && !def.Actions.empty()) {
            curPtr = &def.Actions.front();
            m_SelectedActionId = curPtr->Id;
        }
        if (!curPtr) return;

        OneShotActionDefinition a = *curPtr;
        ImGui::Separator();
        if (ImGui::SmallButton("Test Play Action")) {
            TriggerPreviewControllerAction(a.Name);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete Action")) {
            RemoveControllerAction(a.Id);
            return;
        }
        bool mod = false;
        int fMode = static_cast<int>(a.FadeMode);
        const char* fModes[] = { "Crossfade", "Inertialize" };
        if (ImGui::Combo("Fade Mode##Act", &fMode, fModes, 2)) {
            a.FadeMode = static_cast<TransitionBlendMode>(fMode);
            mod = true;
        }
        mod |= ImGui::InputInt("Priority##Act", &a.Priority);
        mod |= ImGui::DragFloat("Fade In (s)##Act", &a.FadeInSeconds, 0.02f, 0.0f, 3.0f);
        mod |= ImGui::DragFloat("Fade Out (s)##Act", &a.FadeOutSeconds, 0.02f, 0.0f, 3.0f);
        const auto* maskDef = a.MaskId.empty() ? nullptr : def.FindMask(a.MaskId);
        if (ImGui::BeginCombo("Mask##Act", maskDef ? maskDef->Name.c_str() : "<Whole Body>")) {
            if (ImGui::Selectable("<Whole Body>", a.MaskId.empty())) { a.MaskId.clear(); mod = true; }
            for (const auto& m : def.Masks) {
                if (ImGui::Selectable(m.Name.c_str(), a.MaskId == m.Id)) { a.MaskId = m.Id; mod = true; }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginCombo("Clip##Act", a.ClipRef.empty() ? "<None>" : PathToUtf8(PathFromUtf8(a.ClipRef).filename()).c_str())) {
            for (const auto& cp : m_CompatibleClipPaths) {
                const std::string ref = ToPreferredAssetRef(cp);
                if (ImGui::Selectable(PathToUtf8(cp.filename()).c_str(), ref == a.ClipRef)) { a.ClipRef = ref; mod = true; }
            }
            ImGui::EndCombo();
        }
        if (mod) {
            UpdateControllerAction(a);
        }
    }

    void AnimationStudioPanel::RenderControllerTelemetrySection() {
        const auto& def = m_ControllerDoc.GetDefinition();
        const ControllerLiveTelemetry tel = GetControllerTelemetry();

        if (!m_ControllerErrors.empty()) {
            for (const auto& err : m_ControllerErrors) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
            }
            ImGui::Separator();
        }

        if (tel.HasValidProgram) {
            ImGui::TextColored(EditorTheme::PlayGreen, "VM: %u active / %u total (%u pruned) | %u regs",
                               tel.ExecutedOps, tel.TotalOps, tel.PrunedOps, tel.RequiredRegisters);
            ImGui::Text("State: %s (phase %.2f)", tel.ActiveStateName.c_str(), tel.NormalizedPhase);
            if (tel.IsTransitioning || tel.IsInertializing) {
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 1.0f, 1.0f), "%s (%.0f%%)",
                                   tel.IsInertializing ? "Inertializing" : "Crossfading",
                                   (tel.IsInertializing ? tel.InertializeProgress : tel.TransitionProgress) * 100.0f);
            }
        } else {
            ImGui::TextDisabled("No valid CompiledPoseProgram yet.");
        }

        // Live Parameter Drivers
        if (m_PreviewControllerAnimator && !def.Parameters.empty() && ImGui::CollapsingHeader("Live Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (const auto& p : def.Parameters) {
                ImGui::PushID(p.Id.c_str());
                if (p.Type == AnimatorParameterType::Float) {
                    float v = m_PreviewControllerAnimator->GetFloat(p.Name, 0.0f);
                    if (ImGui::DragFloat(p.Name.c_str(), &v, 0.02f)) {
                        SetPreviewControllerParameterFloat(p.Name, v);
                    }
                } else if (p.Type == AnimatorParameterType::Int) {
                    int v = m_PreviewControllerAnimator->GetInt(p.Name, 0);
                    if (ImGui::InputInt(p.Name.c_str(), &v)) {
                        SetPreviewControllerParameterInt(p.Name, static_cast<int32_t>(v));
                    }
                } else if (p.Type == AnimatorParameterType::Bool) {
                    bool v = m_PreviewControllerAnimator->GetBool(p.Name, false);
                    if (ImGui::Checkbox(p.Name.c_str(), &v)) {
                        SetPreviewControllerParameterBool(p.Name, v);
                    }
                } else if (p.Type == AnimatorParameterType::Trigger) {
                    if (ImGui::SmallButton(("Trigger: " + p.Name).c_str())) {
                        TriggerPreviewControllerParameter(p.Name);
                    }
                }
                ImGui::PopID();
            }
        }

        if (!tel.CurveValues.empty() && ImGui::CollapsingHeader("Evaluated Float Curves", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (const auto& [name, val] : tel.CurveValues) {
                ImGui::BulletText("%s = %.3f", name.c_str(), val);
            }
        }

        if (!m_PreviewRecentEvents.empty() && ImGui::CollapsingHeader("Preview Gameplay Events", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (auto it = m_PreviewRecentEvents.rbegin(); it != m_PreviewRecentEvents.rend(); ++it) {
                ImGui::BulletText("%s", it->c_str());
            }
        }
        RenderPoseSearchDebuggerSection();
    }

    void AnimationStudioPanel::RenderControllerFSMGraphPane(float width, float height) {
        ImGui::BeginChild("##AnimControllerFSMGraph", ImVec2(width, height), true);
        const auto& def = m_ControllerDoc.GetDefinition();

        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputText("##NewStateName", m_NewStateNameBuf, sizeof(m_NewStateNameBuf));
        ImGui::SameLine();
        if (ImGui::SmallButton("+ State##FSM")) {
            StateDefinition s;
            s.Id = GenerateAnimationId();
            s.Name = m_NewStateNameBuf[0] ? m_NewStateNameBuf : ("State_" + std::to_string(def.States.size() + 1));
            s.NodeType = AnimationNodeType::Clip;
            if (!m_CompatibleClipPaths.empty()) s.MotionAssetRef = ToPreferredAssetRef(m_CompatibleClipPaths.front());
            s.GraphPosition = { 40.0f + static_cast<float>(def.States.size()) * 220.0f, 40.0f };
            AddControllerState(s);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Frame All##FSM")) {
            m_ControllerCanvas.FrameAll(BuildControllerCanvasModel(), 60.0f);
        }

        const NodeCanvasModel model = BuildControllerCanvasModel();
        NodeCanvasCallbacks cb;
        cb.CanConnect = [&](uint64_t fromID, std::string_view fromPin, uint64_t toID, std::string_view toPin, std::string* reason) -> bool {
            (void)fromPin; (void)toPin;
            if (toID == 1) {
                if (reason) *reason = "Cannot transition into Any State";
                return false;
            }
            if (fromID < 1 || toID < 2) return false;
            return true;
        };
        cb.OnConnect = [&](uint64_t fromID, std::string_view fromPin, uint64_t toID, std::string_view toPin, std::string* reason) -> bool {
            (void)fromPin; (void)toPin; (void)reason;
            if (toID < 2 || toID - 2 >= def.States.size()) return false;
            TransitionDefinition tr;
            tr.Id = GenerateAnimationId();
            tr.IsAnyState = (fromID == 1);
            if (!tr.IsAnyState) {
                if (fromID - 2 >= def.States.size()) return false;
                tr.FromState = def.States[fromID - 2].Id;
            }
            tr.ToState = def.States[toID - 2].Id;
            tr.CrossfadeSeconds = 0.2f;
            tr.BlendMode = TransitionBlendMode::Crossfade;
            return AddControllerTransition(tr, reason);
        };
        cb.OnSelectionChanged = [&](const std::vector<uint64_t>& selIds) {
            if (selIds.empty()) return;
            const uint64_t nid = selIds.front();
            if (nid >= 2 && nid - 2 < def.States.size()) {
                m_ControllerDoc.SelectState(def.States[nid - 2].Id);
                m_ControllerTab = ControllerAuthoringTab::Inspector;
            }
        };
        cb.OnWireSelected = [&](size_t wireIdx, const NodeCanvasWire& wire) {
            (void)wireIdx;
            if (wire.WireID > 0 && wire.WireID - 1 < def.Transitions.size()) {
                m_ControllerDoc.SelectTransition(def.Transitions[wire.WireID - 1].Id);
                m_ControllerTab = ControllerAuthoringTab::Inspector;
            }
        };
        cb.OnDeleteSelected = [&](const std::vector<uint64_t>& selIds) {
            for (uint64_t nid : selIds) {
                if (nid >= 2 && nid - 2 < def.States.size()) {
                    RemoveControllerState(def.States[nid - 2].Id);
                }
            }
        };
        cb.OnDeleteWire = [&](size_t wireIdx, const NodeCanvasWire& wire) {
            (void)wireIdx;
            if (wire.WireID > 0 && wire.WireID - 1 < def.Transitions.size()) {
                RemoveControllerTransition(def.Transitions[wire.WireID - 1].Id);
            }
        };
        cb.OnNodeDoubleClicked = [&](uint64_t nid) {
            if (nid >= 2 && nid - 2 < def.States.size()) {
                OpenStateClipInClipMode(def.States[nid - 2].Id);
            }
        };
        cb.OnBeginMove = [&]() {
            if (!m_ControllerDoc.IsInTransaction()) {
                m_ControllerNodeDragActive = m_ControllerDoc.BeginTransaction();
            }
        };
        cb.OnMoveNodes = [&](const std::vector<std::pair<uint64_t, std::array<float, 2>>>& updates) {
            auto* cand = m_ControllerDoc.GetTransactionCandidate();
            if (!cand) return;
            for (const auto& [nid, pos] : updates) {
                if (nid >= 2 && nid - 2 < cand->States.size()) {
                    cand->States[nid - 2].GraphPosition = { pos[0], pos[1] };
                }
            }
        };
        cb.OnEndMove = [&](bool cancelled) {
            if (!m_ControllerNodeDragActive) return;
            m_ControllerNodeDragActive = false;
            if (cancelled) {
                m_ControllerDoc.CancelTransaction();
            } else {
                if (auto* cand = m_ControllerDoc.GetTransactionCandidate()) {
                    ++cand->LayoutRevision;
                }
                m_ControllerDoc.CommitTransaction("Move FSM States");
                m_ControllerCompiledRev = m_ControllerDoc.GetCurrentRevision();
            }
        };

        m_ControllerCanvas.Draw("##AnimFSMCanvas", model, cb);
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderControllerAuthoringPane(float height) {
        ImGui::BeginChild("##AnimControllerAuthoringPane", ImVec2(0.0f, height), true);
        struct TabDef { ControllerAuthoringTab Tab; const char* Label; };
        const TabDef tabs[] = {
            { ControllerAuthoringTab::Inspector,  "Inspector" },
            { ControllerAuthoringTab::Parameters, "Params" },
            { ControllerAuthoringTab::Masks,      "Masks" },
            { ControllerAuthoringTab::Layers,     "Layers" },
            { ControllerAuthoringTab::Actions,    "Actions" }
        };
        for (size_t i = 0; i < 5; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_ControllerTab == tabs[i].Tab);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
            if (ImGui::SmallButton((std::string(tabs[i].Label) + "##CtrlTab").c_str())) {
                m_ControllerTab = tabs[i].Tab;
            }
            if (active) ImGui::PopStyleColor();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reload##Ctrl")) {
            ReloadControllerDocument(false);
        }
        ImGui::Separator();

        switch (m_ControllerTab) {
            case ControllerAuthoringTab::Inspector:  RenderControllerInspectorTab(); break;
            case ControllerAuthoringTab::Parameters: RenderControllerParametersTab(); break;
            case ControllerAuthoringTab::Masks:      RenderControllerMasksTab(); break;
            case ControllerAuthoringTab::Layers:     RenderControllerLayersTab(); break;
            case ControllerAuthoringTab::Actions:    RenderControllerActionsTab(); break;
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderControllerMode(float height) {
        ImGui::BeginChild("##AnimControllerCompact", ImVec2(0.0f, height), true);
        RenderControllerAuthoringPane(height * 0.62f);
        ImGui::BeginChild("##AnimControllerCompactTelemetry", ImVec2(0.0f, 0.0f), true);
        RenderControllerTelemetrySection();
        ImGui::EndChild();
        ImGui::EndChild();
    }


} // namespace Kite
