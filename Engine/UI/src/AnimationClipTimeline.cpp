#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::CancelKeyDrag() {
        if (m_ClipDragActive) {
            m_SelectedKeys = m_ClipDragAnchorSelection;
        }
        m_ClipDoc.CancelTransaction();
        m_ClipDragActive = false;
        m_ClipDragHasError = false;
        m_ClipDragError.clear();
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
    }

    bool AnimationStudioPanel::BeginCurveKeyDrag(const std::string& curveName, size_t keyIndex, std::string* outError) {
        const auto* curve = FindConstCurve(m_ClipDoc.GetDefinition(), curveName);
        if (!curve || keyIndex >= curve->Keys.size()) {
            if (outError) *outError = "Curve or key index not found for drag.";
            return false;
        }
        if (m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "Another clip transaction is already active.";
            return false;
        }
        if (!m_ClipDoc.BeginTransaction()) {
            if (outError) *outError = "Failed to begin curve drag transaction.";
            return false;
        }
        m_CurveDragActive = true;
        m_CurveDragName = curveName;
        m_CurveDragKeyIndex = keyIndex;
        m_CurveDragHadChange = false;
        m_CurveDragHasError = false;
        m_CurveDragError.clear();
        m_ActiveCurveName = curveName;
        m_SelectedCurveKeyIndex = static_cast<int>(keyIndex);
        return true;
    }

    bool AnimationStudioPanel::UpdateCurveKeyDrag(float newTime, float newValue, bool forceFreeMove, std::string* outError) {
        if (!m_CurveDragActive || !m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "No active curve drag transaction.";
            return false;
        }
        auto* cand = m_ClipDoc.GetTransactionCandidate();
        if (!cand) return false;
        auto* curve = FindMutableCurve(*cand, m_CurveDragName);
        if (!curve || m_CurveDragKeyIndex >= curve->Keys.size()) {
            m_CurveDragHasError = true;
            m_CurveDragError = "Curve key missing during drag.";
            if (outError) *outError = m_CurveDragError;
            return false;
        }
        const float dur = std::max(0.0f, cand->Duration);
        const float fps = cand->FrameRate > 0.0f ? cand->FrameRate : 30.0f;
        float t = newTime;
        if (m_TimelineSnap && !forceFreeMove) {
            t = std::round(t * fps) / fps;
        }
        if (t >= -1e-5f && t < 0.0f) t = 0.0f;
        if (t <= dur + 1e-5f && t > dur) t = dur;
        if (!std::isfinite(t) || t < 0.0f || t > dur || !std::isfinite(newValue)) {
            m_CurveDragHasError = true;
            m_CurveDragError = "Curve key time or value out of valid bounds.";
            if (outError) *outError = m_CurveDragError;
            return false;
        }
        if (HasTimeCollision(curve->Keys, t, m_CurveDragKeyIndex)) {
            m_CurveDragHasError = true;
            m_CurveDragError = "Curve key time collides with existing key.";
            if (outError) *outError = m_CurveDragError;
            return false;
        }

        Keyframe<float> updated = curve->Keys[m_CurveDragKeyIndex];
        updated.TimeStamp = t;
        updated.Value = newValue;
        curve->Keys.erase(curve->Keys.begin() + static_cast<ptrdiff_t>(m_CurveDragKeyIndex));
        auto it = std::upper_bound(curve->Keys.begin(), curve->Keys.end(), t, [](float tv, const auto& ex) { return tv < ex.TimeStamp; });
        m_CurveDragKeyIndex = static_cast<size_t>(it - curve->Keys.begin());
        curve->Keys.insert(it, updated);
        m_SelectedCurveKeyIndex = static_cast<int>(m_CurveDragKeyIndex);
        m_CurveDragHasError = false;
        m_CurveDragError.clear();
        m_CurveDragHadChange = true;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        return true;
    }

    bool AnimationStudioPanel::EndCurveKeyDrag(const std::string& label, std::string* outError) {
        if (!m_CurveDragActive || !m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "No active curve drag transaction.";
            return false;
        }
        if (m_CurveDragHasError) {
            const std::string err = m_CurveDragError;
            CancelCurveKeyDrag();
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        std::string err;
        const bool ok = m_ClipDoc.CommitTransaction(label, &err);
        if (!ok) {
            m_ClipDoc.CancelTransaction();
            m_CurveDragActive = false;
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            return false;
        }
        m_CurveDragActive = false;
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    void AnimationStudioPanel::CancelCurveKeyDrag() {
        m_ClipDoc.CancelTransaction();
        m_CurveDragActive = false;
        m_CurveDragHasError = false;
        m_CurveDragError.clear();
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
    }

    bool AnimationStudioPanel::ReloadClipDocument(bool discardDirty, std::string* outError) {
        std::string err;
        const LifecycleResult res = m_ClipDoc.Reload(&err);
        if (res == LifecycleResult::Executed) {
            m_SelectedKeys.clear();
            m_SelectedCurveKeyIndex = -1;
            m_ClipPreviewRev = 0;
            if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            m_StatusBanner = "Reloaded Clip: " + m_ClipDoc.GetDefinition().Name;
            m_StatusIsError = false;
            return true;
        }
        if (res == LifecycleResult::PendingConfirmation) {
            if (!discardDirty) {
                err = "Unsaved changes present; confirm discard before reloading.";
                if (outError) *outError = err;
                m_StatusBanner = err;
                m_StatusIsError = true;
                return false;
            }
            const LifecycleResult discardRes = m_ClipDoc.ConfirmDiscardAndProceed(&err);
            if (discardRes == LifecycleResult::Executed) {
                m_SelectedKeys.clear();
                m_SelectedCurveKeyIndex = -1;
                m_ClipPreviewRev = 0;
                if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
                m_StatusBanner = "Reloaded Clip: " + m_ClipDoc.GetDefinition().Name;
                m_StatusIsError = false;
                return true;
            }
            m_ClipDoc.CancelPendingAction();
        }
        if (outError) *outError = err.empty() ? "Failed reloading clip from disk." : err;
        m_StatusBanner = outError ? *outError : err;
        m_StatusIsError = true;
        return false;
    }


    void AnimationStudioPanel::RenderClipSelectedKeyInspector() {
        ImGui::TextColored(EditorTheme::CatAnimation, "Selection & Keyframe Details");
        ImGui::Separator();
        if (m_SelectedKeys.empty()) {
            ImGui::TextDisabled("Click a keyframe diamond, FloatCurve point, Event, or SyncMarker.");
            return;
        }
        ImGui::Text("Selected Keys: %zu", m_SelectedKeys.size());
        if (m_SelectedKeys.size() > 1) {
            ImGui::TextDisabled("Multi-key selection active. Drag in Dope Sheet, Copy (Ctrl+C), or Delete.");
            return;
        }

        const ClipKeyRef ref = m_SelectedKeys.front();
        const auto& def = m_ClipDoc.GetDefinition();

        if (ref.TrackKind == ClipTrackKind::Position || ref.TrackKind == ClipTrackKind::Scale) {
            const auto* ch = FindConstChannel(def, ref.TrackName);
            if (!ch) return;
            const auto& vec = (ref.TrackKind == ClipTrackKind::Position) ? ch->Positions : ch->Scales;
            if (ref.KeyIndex >= vec.size()) return;
            ImGui::Text("%s (%s) @ %.3f s", ref.TrackName.c_str(),
                        ref.TrackKind == ClipTrackKind::Position ? "Position" : "Scale",
                        vec[ref.KeyIndex].TimeStamp);
            glm::vec3 val = vec[ref.KeyIndex].Value;
            if (ImGui::DragFloat3("Value##SelVec3", glm::value_ptr(val), 0.01f)) {
                EditSelectedVec3Key(val);
            }
        } else if (ref.TrackKind == ClipTrackKind::Rotation) {
            const auto* ch = FindConstChannel(def, ref.TrackName);
            if (!ch || ref.KeyIndex >= ch->Rotations.size()) return;
            ImGui::Text("%s (Rotation) @ %.3f s", ref.TrackName.c_str(), ch->Rotations[ref.KeyIndex].TimeStamp);
            glm::vec3 eulerDeg = glm::degrees(glm::eulerAngles(ch->Rotations[ref.KeyIndex].Value));
            if (ImGui::DragFloat3("Euler (deg)##SelRot", glm::value_ptr(eulerDeg), 0.5f)) {
                EditSelectedQuatKey(glm::quat(glm::radians(eulerDeg)));
            }
        } else if (ref.TrackKind == ClipTrackKind::FloatCurve) {
            const auto* c = FindConstCurve(def, ref.TrackName);
            if (!c || ref.KeyIndex >= c->Keys.size()) return;
            const auto& k = c->Keys[ref.KeyIndex];
            ImGui::Text("Curve %s @ %.3f s", c->Name.c_str(), k.TimeStamp);
            float t = k.TimeStamp;
            float v = k.Value;
            float inT = k.InTangent.x;
            float outT = k.OutTangent.x;
            bool edit = ImGui::DragFloat("Time##SelCurveT", &t, 0.01f, 0.0f, std::max(0.001f, def.Duration));
            edit |= ImGui::DragFloat("Value##SelCurveV", &v, 0.01f);
            if (c->Interpolation == AnimationInterpolation::CubicSpline) {
                edit |= ImGui::DragFloat("InTangent##SelCurveIT", &inT, 0.05f);
                edit |= ImGui::DragFloat("OutTangent##SelCurveOT", &outT, 0.05f);
            }
            if (edit) {
                EditFloatCurveKey(c->Name, ref.KeyIndex, t, v, inT, outT);
            }
        } else if (ref.TrackKind == ClipTrackKind::Event) {
            if (ref.KeyIndex >= def.Events.size()) return;
            AnimationEventDefinition ev = def.Events[ref.KeyIndex];
            char nameBuf[128]{};
            std::snprintf(nameBuf, sizeof(nameBuf), "%s", ev.Name.c_str());
            char strBuf[128]{};
            std::snprintf(strBuf, sizeof(strBuf), "%s", ev.StringParam.c_str());
            char jointBuf[128]{};
            std::snprintf(jointBuf, sizeof(jointBuf), "%s", ev.JointRef.c_str());
            bool changed = false;
            if (ImGui::InputText("Event Name##SelEv", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                ev.Name = nameBuf;
                changed = true;
            }
            changed |= ImGui::DragFloat("Time##SelEv", &ev.Time, 0.01f, 0.0f, std::max(0.001f, def.Duration));
            if (ImGui::InputText("StringParam##SelEv", strBuf, sizeof(strBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                ev.StringParam = strBuf;
                changed = true;
            }
            changed |= ImGui::DragFloat("FloatParam##SelEv", &ev.FloatParam, 0.05f);
            changed |= ImGui::InputInt("IntParam##SelEv", &ev.IntParam);
            if (ImGui::InputText("JointRef##SelEv", jointBuf, sizeof(jointBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                ev.JointRef = jointBuf;
                changed = true;
            }
            if (changed) {
                ev.Time = std::clamp(ev.Time, 0.0f, std::max(0.0f, def.Duration));
                m_ClipDoc.UpdateEvent(ev);
                m_ClipPreviewRev = 0;
            }
        } else if (ref.TrackKind == ClipTrackKind::SyncMarker) {
            if (ref.KeyIndex >= def.SyncMarkers.size()) return;
            SyncMarkerDefinition mk = def.SyncMarkers[ref.KeyIndex];
            char nameBuf[128]{};
            std::snprintf(nameBuf, sizeof(nameBuf), "%s", mk.Name.c_str());
            bool changed = false;
            if (ImGui::InputText("Marker Name##SelMk", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                mk.Name = nameBuf;
                changed = true;
            }
            changed |= ImGui::DragFloat("Time##SelMk", &mk.Time, 0.01f, 0.0f, std::max(0.001f, def.Duration));
            if (changed) {
                mk.Time = std::clamp(mk.Time, 0.0f, std::max(0.0f, def.Duration));
                m_ClipDoc.UpdateSyncMarker(mk);
                m_ClipPreviewRev = 0;
            }
        }
    }

    void AnimationStudioPanel::RenderClipDopeSheet(float width, float height) {
        ImGui::BeginChild("##AnimClipDopeSheet", ImVec2(width, height), true);
        const AnimationClipDefinition* txCand = m_ClipDoc.IsInTransaction()
            ? const_cast<AnimationEditorDocument&>(m_ClipDoc).GetTransactionCandidate()
            : nullptr;
        const AnimationClipDefinition& def = txCand ? *txCand : m_ClipDoc.GetDefinition();
        const float duration = std::max(0.001f, def.Duration);
        const float labelColW = 180.0f;
        const float timelineVisW = std::max(120.0f, ImGui::GetContentRegionAvail().x - labelColW - 8.0f);
        const float trackW = timelineVisW * std::max(0.25f, m_TimelineZoom);
        const float rowH = 22.0f;
        const float rulerH = 22.0f;

        const auto rows = BuildDopeSheetRows(def);
        const float contentH = rulerH + static_cast<float>(rows.size()) * rowH;

        ImGui::BeginChild("##DopeSheetScroll", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_HorizontalScrollbar);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 canvasSize(labelColW + trackW, std::max(contentH, ImGui::GetContentRegionAvail().y));

        // Time ruler background
        const ImVec2 rulerMin(origin.x + labelColW, origin.y);
        const ImVec2 rulerMax(origin.x + labelColW + trackW, origin.y + rulerH);
        dl->AddRectFilled(origin, ImVec2(origin.x + labelColW, origin.y + rulerH), IM_COL32(28, 31, 38, 255));
        dl->AddText(ImVec2(origin.x + 6.0f, origin.y + 4.0f), IM_COL32(180, 190, 210, 255), "Track");
        dl->AddRectFilled(rulerMin, rulerMax, IM_COL32(22, 24, 30, 255));
        for (int tick = 0; tick <= 10; ++tick) {
            const float f = static_cast<float>(tick) * 0.1f;
            const float x = rulerMin.x + f * trackW;
            dl->AddLine(ImVec2(x, rulerMin.y), ImVec2(x, origin.y + canvasSize.y), IM_COL32(42, 46, 56, 150));
            char tbuf[32];
            std::snprintf(tbuf, sizeof(tbuf), "%.2fs", f * duration);
            dl->AddText(ImVec2(x + 2.0f, rulerMin.y + 3.0f), IM_COL32(160, 170, 185, 220), tbuf);
        }

        // Draw rows & keyframes
        bool clickedAnyKey = false;
        const ImGuiIO& io = ImGui::GetIO();
        for (size_t r = 0; r < rows.size(); ++r) {
            const float ry0 = origin.y + rulerH + static_cast<float>(r) * rowH;
            const float ry1 = ry0 + rowH;
            const float cy = 0.5f * (ry0 + ry1);
            const bool isRevealed = (!m_RevealedBoneTrack.empty() && rows[r].TrackName == m_RevealedBoneTrack);
            if (m_ScrollToSelectedTrack && isRevealed && rows[r].Kind == ClipTrackKind::Position) {
                ImGui::SetCursorScreenPos(ImVec2(origin.x, ry0));
                ImGui::SetScrollHereY(0.35f);
                m_ScrollToSelectedTrack = false;
            }

            const ImU32 labelBg = isRevealed ? IM_COL32(55, 68, 45, 230) : ((r & 1) ? IM_COL32(26, 28, 34, 255) : IM_COL32(30, 33, 40, 255));
            const ImU32 trackBg = isRevealed ? IM_COL32(38, 46, 36, 220) : ((r & 1) ? IM_COL32(20, 22, 27, 255) : IM_COL32(24, 26, 32, 255));
            dl->AddRectFilled(ImVec2(origin.x, ry0), ImVec2(origin.x + labelColW, ry1), labelBg);
            dl->AddRectFilled(ImVec2(rulerMin.x, ry0), ImVec2(rulerMax.x, ry1), trackBg);
            dl->AddLine(ImVec2(origin.x, ry1), ImVec2(origin.x + labelColW + trackW, ry1), IM_COL32(38, 42, 50, 180));
            dl->AddText(ImVec2(origin.x + 6.0f, ry0 + 4.0f),
                        isRevealed ? IM_COL32(255, 225, 110, 255) : IM_COL32(205, 212, 224, 240),
                        rows[r].Label.c_str());

            auto drawKeyAt = [&](size_t keyIdx, float t, ImU32 baseCol) {
                const float kx = rulerMin.x + std::clamp(t / duration, 0.0f, 1.0f) * trackW;
                const ClipKeyRef ref{ rows[r].Kind, rows[r].TrackName, keyIdx };
                const bool sel = std::find(m_SelectedKeys.begin(), m_SelectedKeys.end(), ref) != m_SelectedKeys.end();
                const float half = sel ? 5.5f : 4.5f;
                const ImU32 col = sel ? IM_COL32(255, 210, 60, 255) : baseCol;
                dl->AddQuadFilled(ImVec2(kx, cy - half), ImVec2(kx + half, cy), ImVec2(kx, cy + half), ImVec2(kx - half, cy), col);
                dl->AddQuad(ImVec2(kx, cy - half), ImVec2(kx + half, cy), ImVec2(kx, cy + half), ImVec2(kx - half, cy), IM_COL32(12, 14, 18, 255));

                if (!m_ClipDragActive && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    const float dx = io.MousePos.x - kx;
                    const float dy = io.MousePos.y - cy;
                    if (dx * dx + dy * dy <= 49.0f) {
                        clickedAnyKey = true;
                        if (io.KeyShift && !m_SelectedKeys.empty()) {
                            float tPrev = t;
                            TryGetClipKeyTime(def, m_SelectedKeys.back(), tPrev);
                            SelectKeyRange(rows[r].Kind, rows[r].TrackName, tPrev, t, io.KeyCtrl);
                        } else {
                            if (!sel) {
                                SelectKey(ref, io.KeyCtrl);
                            }
                            m_DopeKeyDragging = true;
                            m_DopeKeyDragStartMouseX = io.MousePos.x;
                            m_DopeKeyDragLastDelta = 0.0f;
                        }
                    }
                }
            };

            switch (rows[r].Kind) {
                case ClipTrackKind::Event:
                    for (size_t i = 0; i < def.Events.size(); ++i) drawKeyAt(i, def.Events[i].Time, IM_COL32(245, 165, 55, 255));
                    break;
                case ClipTrackKind::SyncMarker:
                    for (size_t i = 0; i < def.SyncMarkers.size(); ++i) drawKeyAt(i, def.SyncMarkers[i].Time, IM_COL32(95, 225, 130, 255));
                    break;
                case ClipTrackKind::FloatCurve:
                    if (const auto* c = FindConstCurve(def, rows[r].TrackName)) {
                        for (size_t i = 0; i < c->Keys.size(); ++i) drawKeyAt(i, c->Keys[i].TimeStamp, IM_COL32(90, 200, 255, 255));
                    }
                    break;
                case ClipTrackKind::Position:
                    if (const auto* ch = FindConstChannel(def, rows[r].TrackName)) {
                        for (size_t i = 0; i < ch->Positions.size(); ++i) drawKeyAt(i, ch->Positions[i].TimeStamp, IM_COL32(235, 105, 105, 255));
                    }
                    break;
                case ClipTrackKind::Rotation:
                    if (const auto* ch = FindConstChannel(def, rows[r].TrackName)) {
                        for (size_t i = 0; i < ch->Rotations.size(); ++i) drawKeyAt(i, ch->Rotations[i].TimeStamp, IM_COL32(115, 215, 120, 255));
                    }
                    break;
                case ClipTrackKind::Scale:
                    if (const auto* ch = FindConstChannel(def, rows[r].TrackName)) {
                        for (size_t i = 0; i < ch->Scales.size(); ++i) drawKeyAt(i, ch->Scales[i].TimeStamp, IM_COL32(110, 160, 250, 255));
                    }
                    break;
            }
        }

        // Playhead line
        const float playheadX = rulerMin.x + std::clamp(m_PreviewTimeSeconds / duration, 0.0f, 1.0f) * trackW;
        dl->AddLine(ImVec2(playheadX, rulerMin.y), ImVec2(playheadX, origin.y + canvasSize.y), IM_COL32(235, 70, 70, 240), 1.8f);

        // Interactive canvas capture for ruler scrub, box selection, key drag & double-click insert
        ImGui::SetCursorScreenPos(origin);
        ImGui::InvisibleButton("##DopeSheetInteractiveCanvas", canvasSize);
        const bool canvasHovered = ImGui::IsItemHovered();

        if (canvasHovered && io.MousePos.x >= rulerMin.x && io.MousePos.y <= rulerMax.y && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float scrubT = std::clamp(((io.MousePos.x - rulerMin.x) / std::max(1.0f, trackW)) * duration, 0.0f, duration);
            m_Playing = false;
            SetPreviewTimeSeconds(SnapTimeIfEnabled(scrubT));
        }

        if (m_DopeKeyDragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
            if (!m_ClipDragActive) {
                BeginKeyDrag();
            }
            if (m_ClipDragActive) {
                const float rawDelta = ((io.MousePos.x - m_DopeKeyDragStartMouseX) / std::max(1.0f, trackW)) * duration;
                if (std::abs(rawDelta - m_DopeKeyDragLastDelta) > 1e-6f) {
                    UpdateKeyDrag(rawDelta, io.KeyShift);
                    m_DopeKeyDragLastDelta = rawDelta;
                }
            }
        }
        if (m_DopeKeyDragging && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (m_ClipDragActive) {
                EndKeyDrag("Move Keyframes");
            }
            m_DopeKeyDragging = false;
        }

        if (canvasHovered && !clickedAnyKey && !m_DopeKeyDragging && io.MousePos.x >= rulerMin.x && io.MousePos.y > rulerMax.y) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                m_DopeBoxSelecting = true;
                m_DopeBoxAnchorScreen = io.MousePos;
            }
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                const int rowIdx = static_cast<int>((io.MousePos.y - rulerMax.y) / rowH);
                if (rowIdx >= 0 && rowIdx < static_cast<int>(rows.size())) {
                    const float tClick = SnapTimeIfEnabled(std::clamp(((io.MousePos.x - rulerMin.x) / std::max(1.0f, trackW)) * duration, 0.0f, duration));
                    const auto& row = rows[rowIdx];
                    if (row.Kind == ClipTrackKind::FloatCurve) {
                        const auto* c = FindConstCurve(def, row.TrackName);
                        InsertFloatCurveKey(row.TrackName, tClick, c ? c->Evaluate(tClick) : 0.0f);
                    } else if (row.Kind == ClipTrackKind::Event) {
                        AnimationEventDefinition ev;
                        ev.Id = GenerateAnimationId();
                        ev.Name = m_NewEventNameBuf[0] ? m_NewEventNameBuf : "Event";
                        ev.Time = tClick;
                        InsertEvent(ev);
                    } else if (row.Kind == ClipTrackKind::SyncMarker) {
                        SyncMarkerDefinition mk;
                        mk.Id = GenerateAnimationId();
                        mk.Name = m_NewMarkerNameBuf[0] ? m_NewMarkerNameBuf : "Sync";
                        mk.Time = tClick;
                        InsertSyncMarker(mk);
                    } else if (row.Kind == ClipTrackKind::Position) {
                        InsertPositionKey(row.TrackName, tClick, glm::vec3(0.0f));
                    } else if (row.Kind == ClipTrackKind::Rotation) {
                        InsertRotationKey(row.TrackName, tClick, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                    } else if (row.Kind == ClipTrackKind::Scale) {
                        InsertScaleKey(row.TrackName, tClick, glm::vec3(1.0f));
                    }
                }
            }
        }

        if (m_DopeBoxSelecting) {
            const ImVec2 bMin(std::min(m_DopeBoxAnchorScreen.x, io.MousePos.x), std::min(m_DopeBoxAnchorScreen.y, io.MousePos.y));
            const ImVec2 bMax(std::max(m_DopeBoxAnchorScreen.x, io.MousePos.x), std::max(m_DopeBoxAnchorScreen.y, io.MousePos.y));
            dl->AddRectFilled(bMin, bMax, IM_COL32(80, 175, 255, 45));
            dl->AddRect(bMin, bMax, IM_COL32(80, 175, 255, 200));
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                const float t0 = std::clamp(((bMin.x - rulerMin.x) / std::max(1.0f, trackW)) * duration, 0.0f, duration);
                const float t1 = std::clamp(((bMax.x - rulerMin.x) / std::max(1.0f, trackW)) * duration, 0.0f, duration);
                const int r0 = static_cast<int>(std::floor((bMin.y - rulerMax.y) / rowH));
                const int r1 = static_cast<int>(std::floor((bMax.y - rulerMax.y) / rowH));
                SelectKeysInBox(t0, t1, r0, r1, io.KeyCtrl);
                m_DopeBoxSelecting = false;
            }
        }

        ImGui::EndChild();
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderClipFloatCurveEditor(float height) {
        ImGui::BeginChild("##AnimClipFloatCurves", ImVec2(0.0f, height), true);
        AnimationClipDefinition* txCand = m_ClipDoc.IsInTransaction() ? m_ClipDoc.GetTransactionCandidate() : nullptr;
        AnimationClipDefinition& activeDef = txCand ? *txCand : const_cast<AnimationClipDefinition&>(m_ClipDoc.GetDefinition());

        ImGui::TextColored(EditorTheme::CatAnimation, "Float Curves");
        ImGui::SameLine();
        if (m_ActiveCurveName.empty() && !activeDef.Curves.empty()) {
            m_ActiveCurveName = activeDef.Curves.front().Name;
        }
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::BeginCombo("##ActiveCurveSelect", m_ActiveCurveName.empty() ? "<None>" : m_ActiveCurveName.c_str())) {
            for (const auto& c : activeDef.Curves) {
                const bool sel = (c.Name == m_ActiveCurveName);
                if (ImGui::Selectable(c.Name.c_str(), sel)) {
                    m_ActiveCurveName = c.Name;
                    m_SelectedCurveKeyIndex = -1;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::InputText("##NewCurveName", m_NewCurveNameBuf, sizeof(m_NewCurveNameBuf));
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Curve")) {
            AddFloatCurve(m_NewCurveNameBuf[0] ? m_NewCurveNameBuf : "CustomCurve", AnimationInterpolation::Linear);
        }

        AnimationFloatCurve* liveCurve = m_ActiveCurveName.empty() ? nullptr : FindMutableCurve(activeDef, m_ActiveCurveName);
        if (!liveCurve) {
            ImGui::TextDisabled("Create or select a Float Curve to edit keys and tangents.");
            ImGui::EndChild();
            return;
        }

        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f);
        if (ImGui::BeginCombo("##CurveInterp", InterpolationLabel(liveCurve->Interpolation))) {
            for (auto m : { AnimationInterpolation::Step, AnimationInterpolation::Linear, AnimationInterpolation::CubicSpline, AnimationInterpolation::StepNext }) {
                if (ImGui::Selectable(InterpolationLabel(m), liveCurve->Interpolation == m)) {
                    SetFloatCurveInterpolation(liveCurve->Name, m);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Val@%.2fs = %.3f", m_PreviewTimeSeconds, liveCurve->Evaluate(m_PreviewTimeSeconds));

        AnimationFloatCurve scratchCurve = *liveCurve;
        AnimationFloatCurve& curveToDraw = m_CurveDragActive ? *liveCurve : scratchCurve;
        const float canvasH = std::max(70.0f, ImGui::GetContentRegionAvail().y - 8.0f);
        const int prevSelectedCurveKey = m_SelectedCurveKeyIndex;
        const AnimationCurveEditResult res = CurveEditorWidget::DrawAnimationFloatCurve(
            liveCurve->Name.c_str(),
            curveToDraw,
            activeDef.Duration,
            m_PreviewTimeSeconds,
            canvasH,
            m_TimelineSnap,
            activeDef.FrameRate,
            &m_SelectedCurveKeyIndex);

        if (!res.Diagnostic.empty()) {
            m_StatusBanner = res.Diagnostic;
            m_StatusIsError = true;
        }
        if ((res.SelectedKeyIndex != prevSelectedCurveKey || res.DragStarted || res.Dragging || res.DragFinished) &&
            res.SelectedKeyIndex >= 0 && res.SelectedKeyIndex < static_cast<int>(curveToDraw.Keys.size())) {
            SelectKey({ ClipTrackKind::FloatCurve, liveCurve->Name, static_cast<size_t>(res.SelectedKeyIndex) }, false);
        }
        if (res.DragStarted && !m_ClipDoc.IsInTransaction()) {
            AnimationFloatCurve draggedState = curveToDraw;
            if (m_ClipDoc.BeginTransaction()) {
                m_CurveDragActive = true;
                m_CurveDragName = liveCurve->Name;
                if (auto* cand = m_ClipDoc.GetTransactionCandidate()) {
                    if (auto* txC = FindMutableCurve(*cand, m_CurveDragName)) {
                        *txC = draggedState;
                    }
                }
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            }
        } else if (res.Dragging && m_CurveDragActive && m_ClipDoc.IsInTransaction()) {
            if (auto* cand = m_ClipDoc.GetTransactionCandidate()) {
                if (auto* txC = FindMutableCurve(*cand, m_CurveDragName)) {
                    *txC = curveToDraw;
                }
            }
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        }
        if (res.DragFinished) {
            if (m_CurveDragActive && m_ClipDoc.IsInTransaction()) {
                if (auto* cand = m_ClipDoc.GetTransactionCandidate()) {
                    if (auto* txC = FindMutableCurve(*cand, m_CurveDragName)) {
                        *txC = curveToDraw;
                    }
                }
                EndCurveKeyDrag("Edit Float Curve Key");
            } else if (!m_ClipDoc.IsInTransaction()) {
                m_ClipDoc.Modify("Insert Float Curve Key", [&](AnimationClipDefinition& d) {
                    if (auto* c = FindMutableCurve(d, liveCurve->Name)) {
                        *c = curveToDraw;
                        return true;
                    }
                    return false;
                });
                m_ClipPreviewRev = 0;
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            }
        }

        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderClipMode(float height) {
        ImGui::BeginChild("##AnimClipInspector", ImVec2(0.0f, height), true);
        const auto& def = m_ClipDoc.GetDefinition();
        ImGui::TextColored(EditorTheme::CatAnimation, "Clip Inspector");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 62.0f);
        if (ImGui::SmallButton("Reload")) {
            ReloadClipDocument(false);
        }
        ImGui::Separator();

        float dur = def.Duration;
        float fps = def.FrameRate;
        ImGui::SetNextItemWidth(90.0f);
        if (ImGui::DragFloat("Duration (s)", &dur, 0.05f, 0.01f, 3600.0f, "%.3f")) {
            m_ClipDoc.Modify("Set Clip Duration", [&](AnimationClipDefinition& d) {
                if (!std::isfinite(dur) || dur <= 0.0f) return false;
                d.Duration = dur;
                return true;
            });
            m_ClipPreviewRev = 0;
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        if (ImGui::DragFloat("FPS", &fps, 1.0f, 1.0f, 240.0f, "%.1f")) {
            m_ClipDoc.Modify("Set Clip FPS", [&](AnimationClipDefinition& d) {
                if (!std::isfinite(fps) || fps <= 0.0f) return false;
                d.FrameRate = fps;
                return true;
            });
        }
        ImGui::Text("Channels: %zu  |  Float Curves: %zu  |  Events: %zu  |  Markers: %zu",
                    def.Channels.size(), def.Curves.size(), def.Events.size(), def.SyncMarkers.size());

        // Add Bone Track or Key at Playhead
        if (m_Skeleton && ImGui::BeginCombo("+ Add Bone Key @ Playhead",
                                            m_SelectedBoneName.empty() ? "<Choose Bone>" : m_SelectedBoneName.c_str())) {
            for (const auto& b : m_Skeleton->GetBones()) {
                if (ImGui::Selectable(b.Name.c_str(), b.Name == m_SelectedBoneName)) {
                    m_SelectedBoneName = b.Name;
                    m_RevealedBoneTrack = b.Name;
                    BoneTransform bind;
                    b.GetBindTransform(bind);
                    InsertPositionKey(b.Name, SnapTimeIfEnabled(m_PreviewTimeSeconds), bind.Translation);
                }
            }
            ImGui::EndCombo();
        }

        // Track Interpolation Settings
        if (!m_SelectedBoneName.empty()) {
            if (const auto* ch = FindConstChannel(def, m_SelectedBoneName)) {
                ImGui::TextDisabled("Active Bone Track: %s", ch->BoneName.c_str());
                auto drawInterp = [&](const char* lbl, ClipTrackKind tk, AnimationInterpolation cur) {
                    ImGui::SetNextItemWidth(95.0f);
                    if (ImGui::BeginCombo(lbl, InterpolationLabel(cur))) {
                        for (auto m : { AnimationInterpolation::Step, AnimationInterpolation::Linear, AnimationInterpolation::CubicSpline, AnimationInterpolation::StepNext }) {
                            if (ImGui::Selectable(InterpolationLabel(m), cur == m)) {
                                SetTrackInterpolation(ch->BoneName, tk, m);
                            }
                        }
                        ImGui::EndCombo();
                    }
                };
                drawInterp("Pos Interp##Trk", ClipTrackKind::Position, ch->PositionsInterpolation);
                drawInterp("Rot Interp##Trk", ClipTrackKind::Rotation, ch->RotationsInterpolation);
                drawInterp("Scale Interp##Trk", ClipTrackKind::Scale, ch->ScalesInterpolation);
            }
        }

        ImGui::Separator();
        RenderClipSelectedKeyInspector();
        ImGui::EndChild();
    }


} // namespace Kite
