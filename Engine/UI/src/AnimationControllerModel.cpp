#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    bool AnimationStudioPanel::AddControllerParameter(const ParameterDefinition& param, std::string* outError) {
        ParameterDefinition p = param;
        if (p.Id.empty()) p.Id = GenerateAnimationId();
        std::vector<std::string> errs;
        if (!p.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid parameter definition." : errs.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!m_ControllerDoc.AddParameter(p)) {
            const std::string msg = "Parameter '" + p.Name + "' collides with an existing parameter ID or name.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        m_ControllerDoc.SelectParameter(p.Id);
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerParameter(const ParameterDefinition& param, std::string* outError) {
        std::vector<std::string> errs;
        if (!param.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid parameter update." : errs.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!m_ControllerDoc.UpdateParameter(param)) {
            const std::string msg = "Failed updating parameter '" + param.Name + "'.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerParameter(const AnimationId& paramId, std::string* outError) {
        if (!m_ControllerDoc.RemoveParameter(paramId)) {
            const std::string msg = "Parameter ID '" + paramId + "' not found.";
            if (outError) *outError = msg;
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddControllerState(const StateDefinition& state, std::string* outError) {
        StateDefinition s = state;
        if (s.Id.empty()) s.Id = GenerateAnimationId();
        std::vector<std::string> errs;
        if (!s.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid state definition." : errs.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!m_ControllerDoc.AddState(s)) {
            const std::string msg = "State '" + s.Name + "' collides with an existing state ID or name.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        m_ControllerDoc.SelectState(s.Id);
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerState(const StateDefinition& state, std::string* outError) {
        std::vector<std::string> errs;
        if (!state.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid state update." : errs.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!m_ControllerDoc.UpdateState(state)) {
            const std::string msg = "State '" + state.Id + "' not found.";
            if (outError) *outError = msg;
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerState(const AnimationId& stateId, std::string* outError) {
        if (!m_ControllerDoc.RemoveState(stateId)) {
            if (outError) *outError = "State ID '" + stateId + "' not found.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetControllerEntryState(const AnimationId& stateId, std::string* outError) {
        if (!m_ControllerDoc.SetEntryState(stateId)) {
            if (outError) *outError = "Entry state ID not found in controller.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddControllerTransition(const TransitionDefinition& trans, std::string* outError) {
        TransitionDefinition tr = trans;
        if (tr.Id.empty()) tr.Id = GenerateAnimationId();
        if (!m_ControllerDoc.AddTransition(tr)) {
            const std::string msg = "Invalid or duplicate transition.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        m_ControllerDoc.SelectTransition(tr.Id);
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerTransition(const TransitionDefinition& trans, std::string* outError) {
        if (!m_ControllerDoc.UpdateTransition(trans)) {
            if (outError) *outError = "Failed updating transition.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerTransition(const AnimationId& transId, std::string* outError) {
        if (!m_ControllerDoc.RemoveTransition(transId)) {
            if (outError) *outError = "Transition ID not found.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddControllerMask(const AvatarMaskDefinition& mask, std::string* outError) {
        AvatarMaskDefinition m = mask;
        if (m.Id.empty()) m.Id = GenerateAnimationId();
        std::vector<std::string> errs;
        if (!m.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid AvatarMask." : errs.front();
            if (outError) *outError = msg;
            return false;
        }
        if (!m_ControllerDoc.AddMask(m)) {
            if (outError) *outError = "Duplicate AvatarMask ID.";
            return false;
        }
        m_SelectedMaskId = m.Id;
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerMask(const AvatarMaskDefinition& mask, std::string* outError) {
        std::vector<std::string> errs;
        if (!mask.Validate(&errs)) {
            const std::string msg = errs.empty() ? "Invalid AvatarMask update." : errs.front();
            if (outError) *outError = msg;
            return false;
        }
        if (!m_ControllerDoc.UpdateMask(mask)) {
            if (outError) *outError = "AvatarMask ID not found.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerMask(const AnimationId& maskId, std::string* outError) {
        if (!m_ControllerDoc.RemoveMask(maskId)) {
            if (outError) *outError = "AvatarMask ID not found.";
            return false;
        }
        if (m_SelectedMaskId == maskId) {
            m_SelectedMaskId = m_ControllerDoc.GetDefinition().Masks.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Masks.front().Id;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddControllerLayer(const AnimationLayerDefinition& layer, std::string* outError) {
        AnimationLayerDefinition l = layer;
        if (l.Id.empty()) l.Id = GenerateAnimationId();
        if (!m_ControllerDoc.AddLayer(l)) {
            const std::string msg = "Invalid or duplicate AnimationLayer.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        m_SelectedLayerId = l.Id;
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerLayer(const AnimationLayerDefinition& layer, std::string* outError) {
        if (!m_ControllerDoc.UpdateLayer(layer)) {
            if (outError) *outError = "Failed updating layer (check WeightParameter / MaskId).";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerLayer(const AnimationId& layerId, std::string* outError) {
        if (!m_ControllerDoc.RemoveLayer(layerId)) {
            if (outError) *outError = "Layer ID not found.";
            return false;
        }
        if (m_SelectedLayerId == layerId) {
            m_SelectedLayerId = m_ControllerDoc.GetDefinition().Layers.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Layers.front().Id;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::ReorderControllerLayers(size_t fromIndex, size_t toIndex, std::string* outError) {
        if (!m_ControllerDoc.ReorderLayers(fromIndex, toIndex)) {
            if (outError) *outError = "Invalid layer reorder indices.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddControllerAction(const OneShotActionDefinition& action, std::string* outError) {
        OneShotActionDefinition a = action;
        if (a.Id.empty()) a.Id = GenerateAnimationId();
        if (!m_ControllerDoc.AddAction(a)) {
            const std::string msg = "Duplicate or invalid OneShot Action.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        m_SelectedActionId = a.Id;
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateControllerAction(const OneShotActionDefinition& action, std::string* outError) {
        if (!m_ControllerDoc.UpdateAction(action)) {
            if (outError) *outError = "Failed updating OneShot Action.";
            return false;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveControllerAction(const AnimationId& actionId, std::string* outError) {
        if (!m_ControllerDoc.RemoveAction(actionId)) {
            if (outError) *outError = "OneShot Action ID not found.";
            return false;
        }
        if (m_SelectedActionId == actionId) {
            m_SelectedActionId = m_ControllerDoc.GetDefinition().Actions.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Actions.front().Id;
        }
        RefreshControllerAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::MoveControllerStateGraphPositions(const std::vector<std::pair<AnimationId, glm::vec2>>& positions, std::string* outError) {
        if (positions.empty()) return true;
        std::string err;
        const bool ok = m_ControllerDoc.Modify("Move FSM States", [&](AnimatorControllerDefinition& def) {
            bool anyChanged = false;
            for (const auto& [stateId, pos] : positions) {
                if (!std::isfinite(pos.x) || !std::isfinite(pos.y)) return false;
                for (auto& st : def.States) {
                    if (st.Id == stateId) {
                        if (st.GraphPosition.x != pos.x || st.GraphPosition.y != pos.y) {
                            st.GraphPosition = pos;
                            anyChanged = true;
                        }
                        break;
                    }
                }
            }
            if (anyChanged) {
                ++def.LayoutRevision;
            }
            return true;
        }, &err);
        if (!ok) {
            if (outError) *outError = err;
            return false;
        }
        m_ControllerCompiledRev = m_ControllerDoc.GetCurrentRevision();
        return true;
    }

    bool AnimationStudioPanel::OpenStateClipInClipMode(const AnimationId& stateId, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        const auto& ctrlDef = m_ControllerDoc.GetDefinition();
        const StateDefinition* st = ctrlDef.FindState(stateId);
        if (!st) st = ctrlDef.FindStateByName(stateId);
        if (!st) return fail("State not found in controller.");

        std::string clipRef = st->MotionAssetRef;
        if (clipRef.empty() && !st->BlendPoints.empty()) {
            clipRef = st->BlendPoints.front().ClipRef;
        }
        if (clipRef.empty()) return fail("State '" + st->Name + "' has no AnimationClip assigned.");

        const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
            ? m_ControllerDoc.GetFilePath()
            : PathToUtf8(m_SkeletonPath);
        const std::filesystem::path resolvedClip = ResolveRefToAbsolute(clipRef, ownerPath);
        if (resolvedClip.empty() || !FileSystem::Exists(resolvedClip)) {
            return fail("Cannot resolve clip asset '" + clipRef + "'.");
        }

        if (m_ClipDoc.IsDirty() && !PathsReferToSameFile(PathFromUtf8(m_ClipDoc.GetFilePath()), resolvedClip)) {
            return fail("Clip document has unsaved edits; save or discard Clip changes first.");
        }

        // Preserve preview camera orientation/zoom/pan and socket preview state seamlessly across Mode jump.
        const float savedYaw = m_CameraYaw;
        const float savedPitch = m_CameraPitch;
        const float savedZoom = m_CameraZoom;
        const glm::vec3 savedPan = m_CameraPanOffset;
        const glm::vec3 savedCenter = m_PreviewFocusCenter;
        const float savedRadius = m_PreviewFocusRadius;
        const bool savedCamReset = m_PreviewCameraReset;
        const bool savedSockEnabled = m_TestSocketEnabled;
        const std::string savedSockBone = m_TestSocketBoneName;
        const glm::vec3 savedSockOffset = m_TestSocketOffset;
        const glm::vec3 savedSockRot = m_TestSocketRotEuler;
        const glm::vec3 savedSockScale = m_TestSocketScale;

        const bool opened = OpenAsset(resolvedClip, outError);

        m_CameraYaw = savedYaw;
        m_CameraPitch = savedPitch;
        m_CameraZoom = savedZoom;
        m_CameraPanOffset = savedPan;
        m_PreviewFocusCenter = savedCenter;
        m_PreviewFocusRadius = savedRadius;
        m_PreviewCameraReset = savedCamReset;
        m_TestSocketEnabled = savedSockEnabled;
        m_TestSocketBoneName = savedSockBone;
        m_TestSocketOffset = savedSockOffset;
        m_TestSocketRotEuler = savedSockRot;
        m_TestSocketScale = savedSockScale;
        SyncPreviewSocketProp();

        if (opened && m_OnOpenClip) {
            m_OnOpenClip(resolvedClip);
        }
        return opened;
    }

    bool AnimationStudioPanel::ReloadControllerDocument(bool discardDirty, std::string* outError) {
        std::string err;
        const LifecycleResult res = m_ControllerDoc.Reload(&err);
        if (res == LifecycleResult::Executed) {
            RefreshControllerAfterUndoRedo();
            m_StatusBanner = "Reloaded Controller: " + m_ControllerDoc.GetDefinition().Name;
            m_StatusIsError = false;
            return true;
        }
        if (res == LifecycleResult::PendingConfirmation) {
            if (!discardDirty) {
                err = "Unsaved controller changes present; confirm discard before reloading.";
                if (outError) *outError = err;
                m_StatusBanner = err;
                m_StatusIsError = true;
                return false;
            }
            if (m_ControllerDoc.ConfirmDiscardAndProceed(&err) == LifecycleResult::Executed) {
                RefreshControllerAfterUndoRedo();
                m_StatusBanner = "Reloaded Controller: " + m_ControllerDoc.GetDefinition().Name;
                m_StatusIsError = false;
                return true;
            }
            m_ControllerDoc.CancelPendingAction();
        }
        if (outError) *outError = err.empty() ? "Failed reloading controller from disk." : err;
        m_StatusBanner = outError ? *outError : err;
        m_StatusIsError = true;
        return false;
    }

    void AnimationStudioPanel::SetPreviewControllerParameterFloat(const std::string& name, float value) {
        if (!std::isfinite(value)) return;
        m_PreviewFloatCache[name] = value;
        if (m_PreviewControllerAnimator) {
            m_PreviewControllerAnimator->SetFloat(name, value);
        }
    }

    void AnimationStudioPanel::SetPreviewControllerParameterInt(const std::string& name, int32_t value) {
        m_PreviewIntCache[name] = value;
        if (m_PreviewControllerAnimator) {
            m_PreviewControllerAnimator->SetInt(name, value);
        }
    }

    void AnimationStudioPanel::SetPreviewControllerParameterBool(const std::string& name, bool value) {
        m_PreviewBoolCache[name] = value;
        if (m_PreviewControllerAnimator) {
            m_PreviewControllerAnimator->SetBool(name, value);
        }
    }

    void AnimationStudioPanel::TriggerPreviewControllerParameter(const std::string& name) {
        if (m_PreviewControllerAnimator) {
            m_PreviewControllerAnimator->SetTrigger(name);
        }
    }

    ActionCommandResult AnimationStudioPanel::TriggerPreviewControllerAction(const std::string& name) {
        if (!m_PreviewControllerAnimator) {
            return {};
        }
        const ActionCommandResult res = m_PreviewControllerAnimator->TriggerAction(name);
        SyncPreviewSocketProp();
        return res;
    }

    void AnimationStudioPanel::StepControllerPreview(float dt) {
        if (m_ControllerCompiledRev != m_ControllerDoc.GetCurrentRevision()) {
            RecompileControllerForPreview();
        }
        if (!m_PreviewControllerAnimator) return;
        m_PreviewControllerAnimator->Update(std::max(0.0f, dt));
        for (const auto& ev : m_PreviewControllerAnimator->GetCommittedEvents()) {
            m_PreviewRecentEvents.push_back(ev.EventName + (ev.FromAction ? " [Action]" : ""));
            if (m_PreviewRecentEvents.size() > 16) {
                m_PreviewRecentEvents.erase(m_PreviewRecentEvents.begin());
            }
        }
        if (auto& sm = m_PreviewControllerAnimator->GetStateMachine()) {
            sm->ClearCommittedEvents();
        }
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            ac.AllowSceneEventDispatch = false;
            ac.ApplyRootMotion = false;
            ac.AnimatorInstance = m_PreviewControllerAnimator;
        }
        SyncPreviewSocketProp();
    }

    ControllerLiveTelemetry AnimationStudioPanel::GetControllerTelemetry() const {
        ControllerLiveTelemetry t;
        t.HasValidProgram = (m_LastValidProgram != nullptr);
        if (m_LastValidProgram) {
            t.TotalOps = static_cast<uint32_t>(m_LastValidProgram->Ops.size());
            t.RequiredRegisters = m_LastValidProgram->RequiredPoseRegisters;
        }
        if (m_PreviewControllerAnimator && m_PreviewControllerAnimator->GetStateMachine()) {
            const auto& sm = *m_PreviewControllerAnimator->GetStateMachine();
            const auto& ist = sm.GetInstanceState();
            t.ActiveStateName = sm.GetCurrentStateName();
            t.NormalizedPhase = static_cast<float>(ist.GetCurrentNormalizedPhase());
            t.IsTransitioning = sm.IsTransitioning();
            t.TransitionProgress = sm.GetTransitionProgress();
            t.IsInertializing = ist.IsInertializing();
            t.InertializeProgress = ist.GetInertializeProgress();
            t.ExecutedOps = ist.GetLastActiveOpCount();
            t.PrunedOps = ist.GetLastPrunedOpCount();
            if (m_LastValidProgram) {
                const auto& curveVals = ist.GetCurveValues();
                for (size_t c = 0; c < m_LastValidProgram->CurveNames.size() && c < curveVals.size(); ++c) {
                    t.CurveValues.emplace_back(m_LastValidProgram->CurveNames[c], curveVals[c]);
                }
            }
        }
        t.RecentEventCount = m_PreviewRecentEvents.size();
        return t;
    }

    NodeCanvasModel AnimationStudioPanel::BuildControllerCanvasModel() const {
        NodeCanvasModel model;
        const auto& def = m_ControllerDoc.GetDefinition();
        const auto& sel = m_ControllerDoc.GetSelection();

        const auto* sm = (m_PreviewControllerAnimator && m_PreviewControllerAnimator->GetStateMachine())
            ? m_PreviewControllerAnimator->GetStateMachine().get()
            : nullptr;
        const AnimatorInstanceState* ist = sm ? &sm->GetInstanceState() : nullptr;

        // Node ID 1 reserved for AnyState
        {
            NodeCanvasNode anyNode;
            anyNode.ID = 1;
            anyNode.Title = "Any State";
            anyNode.Subtitle = "Global Transitions";
            anyNode.Position = { -260.0f, -80.0f };
            anyNode.MinWidth = 152.0f;
            anyNode.HeaderColor = IM_COL32(102, 58, 126, 255);
            anyNode.Outputs.push_back({ "Out", "Transition", IM_COL32(220, 150, 250, 255), false, "" });
            model.Nodes.push_back(std::move(anyNode));
        }

        const std::unordered_map<std::string, uint64_t>* dummyPtr = nullptr;
        (void)dummyPtr;
        std::unordered_map<AnimationId, uint64_t> stateIdToNodeId;
        stateIdToNodeId.reserve(def.States.size());

        const int32_t activeIdx = ist ? ist->GetCurrentStateIndex() : -1;
        const int32_t targetIdx = ist ? ist->GetTargetStateIndex() : -1;
        const float activePhase = ist ? static_cast<float>(ist->GetCurrentNormalizedPhase()) : 0.0f;

        for (size_t i = 0; i < def.States.size(); ++i) {
            const auto& st = def.States[i];
            const uint64_t nid = static_cast<uint64_t>(2 + i);
            stateIdToNodeId[st.Id] = nid;

            NodeCanvasNode node;
            node.ID = nid;
            node.Title = (def.EntryStateId == st.Id) ? (st.Name + " [Entry]") : st.Name;
            node.Subtitle = StateNodeTypeLabel(st.NodeType);
            node.Position = { st.GraphPosition.x, st.GraphPosition.y };
            node.MinWidth = 188.0f;

            const bool isEntry = (def.EntryStateId == st.Id);
            if (isEntry) {
                node.HeaderColor = IM_COL32(52, 110, 74, 255);
            } else if (st.NodeType == AnimationNodeType::BlendSpace1D) {
                node.HeaderColor = IM_COL32(64, 92, 134, 255);
            } else if (st.NodeType == AnimationNodeType::BlendSpace2D) {
                node.HeaderColor = IM_COL32(50, 108, 126, 255);
            } else {
                node.HeaderColor = IM_COL32(56, 84, 122, 255);
            }

            node.Selected = (sel.Kind == ControllerSelectionKind::State && sel.SelectedId == st.Id);
            node.HasError = std::find(m_ControllerErrorNodeIds.begin(), m_ControllerErrorNodeIds.end(), st.Id) != m_ControllerErrorNodeIds.end();
            if (node.HasError && !m_ControllerErrors.empty()) {
                node.DiagnosticText = m_ControllerErrors.front().substr(0, std::min<size_t>(42, m_ControllerErrors.front().size()));
            }

            int32_t progStateIdx = -1;
            if (m_LastValidProgram) {
                progStateIdx = m_LastValidProgram->FindStateIndex(st.Id);
                if (progStateIdx < 0) progStateIdx = m_LastValidProgram->FindStateIndex(st.Name);
            }
            node.IsActive = (progStateIdx >= 0 && (progStateIdx == activeIdx || (ist && ist->IsTransitioning() && progStateIdx == targetIdx)));
            if (node.IsActive && progStateIdx == activeIdx) {
                node.NormalizedPhase = activePhase;
            }

            node.Inputs.push_back({ "In", "Transition", IM_COL32(196, 210, 232, 255), false, StateNodeTypeLabel(st.NodeType) });
            node.Outputs.push_back({ "Out", "Transition", IM_COL32(196, 210, 232, 255), false, st.MotionAssetRef.empty() ? "" : PathToUtf8(PathFromUtf8(st.MotionAssetRef).stem()) });
            model.Nodes.push_back(std::move(node));
        }

        const bool isFading = (sm && sm->IsTransitioning());
        const float fadeProg = isFading ? sm->GetTransitionProgress() : 0.0f;

        for (size_t ti = 0; ti < def.Transitions.size(); ++ti) {
            const auto& tr = def.Transitions[ti];
            const uint64_t fromNode = tr.IsAnyState ? 1 : (stateIdToNodeId.count(tr.FromState) ? stateIdToNodeId[tr.FromState] : 0);
            const uint64_t toNode = stateIdToNodeId.count(tr.ToState) ? stateIdToNodeId[tr.ToState] : 0;
            if (fromNode == 0 || toNode == 0) continue;

            for (auto& n : model.Nodes) {
                if (n.ID == fromNode && !n.Outputs.empty()) n.Outputs.front().Connected = true;
                if (n.ID == toNode && !n.Inputs.empty()) n.Inputs.front().Connected = true;
            }

            NodeCanvasWire w;
            w.WireID = static_cast<uint64_t>(1 + ti);
            w.FromNodeID = fromNode;
            w.FromPin = "Out";
            w.ToNodeID = toNode;
            w.ToPin = "In";
            w.Directed = true;
            w.Selected = (sel.Kind == ControllerSelectionKind::Transition && sel.SelectedId == tr.Id);
            w.Color = (tr.BlendMode == TransitionBlendMode::Inertialize)
                ? IM_COL32(140, 212, 255, 240)
                : IM_COL32(215, 220, 230, 230);

            char labelBuf[48];
            std::snprintf(labelBuf, sizeof(labelBuf), "%s %.2fs",
                          tr.BlendMode == TransitionBlendMode::Inertialize ? "Inertial" : "Fade",
                          tr.CrossfadeSeconds);
            w.Label = labelBuf;

            if (isFading && sm && sm->GetCurrentStateName() == (def.FindState(tr.FromState) ? def.FindState(tr.FromState)->Name : "") &&
                m_LastValidProgram && targetIdx >= 0 && static_cast<size_t>(targetIdx) < m_LastValidProgram->States.size() &&
                m_LastValidProgram->States[targetIdx].Id == tr.ToState) {
                w.FadeHighlight = fadeProg;
            }
            model.Wires.push_back(std::move(w));
        }

        model.Catalog = {
            { "Clip", "Animation Clip State", "States", "clip state motion", std::nullopt },
            { "BlendSpace1D", "1D BlendSpace State", "States", "blend 1d locomotion", std::nullopt },
            { "BlendSpace2D", "2D BlendSpace State", "States", "blend 2d delaunay strafe", std::nullopt }
        };
        model.OpenCreateMenuOnWireDrop = false;
        return model;
    }


} // namespace Kite
