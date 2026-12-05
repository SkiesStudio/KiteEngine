#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    float AnimationStudioPanel::SnapTimeIfEnabled(float t) const {
        if (!m_TimelineSnap) return t;
        const float fps = m_ClipDoc.GetDefinition().FrameRate > 0.0f ? m_ClipDoc.GetDefinition().FrameRate : 30.0f;
        return std::round(t * fps) / fps;
    }

    int AnimationStudioPanel::GetDopeSheetRowCount() const {
        const auto& def = m_ClipDoc.GetDefinition();
        return 2 + static_cast<int>(def.Curves.size()) + static_cast<int>(def.Channels.size()) * 3;
    }

    void AnimationStudioPanel::RepairClipKeySelection() {
        const auto& def = m_ClipDoc.GetDefinition();
        std::vector<ClipKeyRef> kept;
        kept.reserve(m_SelectedKeys.size());
        float unused = 0.0f;
        for (const auto& ref : m_SelectedKeys) {
            if (TryGetClipKeyTime(def, ref, unused)) {
                kept.push_back(ref);
            }
        }
        m_SelectedKeys = std::move(kept);
    }

    void AnimationStudioPanel::SelectKey(const ClipKeyRef& ref, bool additive) {
        if (!additive) {
            m_SelectedKeys.clear();
        }
        if (std::find(m_SelectedKeys.begin(), m_SelectedKeys.end(), ref) == m_SelectedKeys.end()) {
            m_SelectedKeys.push_back(ref);
        }
    }

    void AnimationStudioPanel::SelectKeyRange(ClipTrackKind kind, const std::string& trackName, float tMin, float tMax, bool additive) {
        if (tMin > tMax) std::swap(tMin, tMax);
        if (!additive) {
            m_SelectedKeys.clear();
        }
        const auto& def = m_ClipDoc.GetDefinition();
        auto addIfInRange = [&](size_t idx, float t) {
            if (t >= tMin - 1e-6f && t <= tMax + 1e-6f) {
                SelectKey({ kind, trackName, idx }, true);
            }
        };
        switch (kind) {
            case ClipTrackKind::Event:
                for (size_t i = 0; i < def.Events.size(); ++i) addIfInRange(i, def.Events[i].Time);
                break;
            case ClipTrackKind::SyncMarker:
                for (size_t i = 0; i < def.SyncMarkers.size(); ++i) addIfInRange(i, def.SyncMarkers[i].Time);
                break;
            case ClipTrackKind::FloatCurve:
                if (const auto* c = FindConstCurve(def, trackName)) {
                    for (size_t i = 0; i < c->Keys.size(); ++i) addIfInRange(i, c->Keys[i].TimeStamp);
                }
                break;
            case ClipTrackKind::Position:
                if (const auto* ch = FindConstChannel(def, trackName)) {
                    for (size_t i = 0; i < ch->Positions.size(); ++i) addIfInRange(i, ch->Positions[i].TimeStamp);
                }
                break;
            case ClipTrackKind::Rotation:
                if (const auto* ch = FindConstChannel(def, trackName)) {
                    for (size_t i = 0; i < ch->Rotations.size(); ++i) addIfInRange(i, ch->Rotations[i].TimeStamp);
                }
                break;
            case ClipTrackKind::Scale:
                if (const auto* ch = FindConstChannel(def, trackName)) {
                    for (size_t i = 0; i < ch->Scales.size(); ++i) addIfInRange(i, ch->Scales[i].TimeStamp);
                }
                break;
        }
    }

    void AnimationStudioPanel::SelectKeysInBox(float tMin, float tMax, int rowMin, int rowMax, bool additive) {
        if (tMin > tMax) std::swap(tMin, tMax);
        if (rowMin > rowMax) std::swap(rowMin, rowMax);
        if (!additive) {
            m_SelectedKeys.clear();
        }
        const auto rows = BuildDopeSheetRows(m_ClipDoc.GetDefinition());
        if (rows.empty()) return;
        const int r0 = std::clamp(rowMin, 0, static_cast<int>(rows.size()) - 1);
        const int r1 = std::clamp(rowMax, 0, static_cast<int>(rows.size()) - 1);
        for (int r = r0; r <= r1; ++r) {
            SelectKeyRange(rows[r].Kind, rows[r].TrackName, tMin, tMax, true);
        }
    }

    bool AnimationStudioPanel::InsertPositionKey(const std::string& boneName, float time, const glm::vec3& value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (boneName.empty()) return fail("Bone name cannot be empty.");
        if (!std::isfinite(time) || time < 0.0f || time > m_ClipDoc.GetDefinition().Duration + 1e-5f) {
            return fail("Position key time is out of range [0, Duration].");
        }
        if (!IsFiniteVec3(value)) return fail("Position key contains non-finite values.");
        if (m_Skeleton && m_Skeleton->FindBoneIndex(boneName) < 0) {
            return fail("Bone '" + boneName + "' does not exist in active rig.");
        }

        std::string err;
        size_t insertedIdx = 0;
        const bool ok = m_ClipDoc.Modify("Insert Position Key", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, boneName);
            if (!ch) {
                AnimationChannel newCh;
                newCh.BoneName = boneName;
                if (m_Skeleton) newCh.BoneIndex = m_Skeleton->FindBoneIndex(boneName);
                def.Channels.push_back(std::move(newCh));
                ch = &def.Channels.back();
            }
            if (HasTimeCollision(ch->Positions, time)) {
                err = "Position key collides with an existing key timestamp.";
                return false;
            }
            Keyframe<glm::vec3> k;
            k.TimeStamp = std::clamp(time, 0.0f, def.Duration);
            k.Value = value;
            auto it = std::upper_bound(ch->Positions.begin(), ch->Positions.end(), k.TimeStamp,
                [](float t, const Keyframe<glm::vec3>& existing) { return t < existing.TimeStamp; });
            insertedIdx = static_cast<size_t>(it - ch->Positions.begin());
            ch->Positions.insert(it, k);
            if (ch->PositionsInterpolation == AnimationInterpolation::CubicSpline && ch->Positions.size() < 2) {
                ch->PositionsInterpolation = AnimationInterpolation::Linear;
            }
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed inserting position key." : err);

        m_SelectedBoneName = boneName;
        m_RevealedBoneTrack = boneName;
        SelectKey({ ClipTrackKind::Position, boneName, insertedIdx }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::InsertRotationKey(const std::string& boneName, float time, const glm::quat& value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (boneName.empty()) return fail("Bone name cannot be empty.");
        if (!std::isfinite(time) || time < 0.0f || time > m_ClipDoc.GetDefinition().Duration + 1e-5f) {
            return fail("Rotation key time is out of range [0, Duration].");
        }
        if (!IsValidQuat(value)) return fail("Rotation quaternion must be finite and non-zero.");
        if (m_Skeleton && m_Skeleton->FindBoneIndex(boneName) < 0) {
            return fail("Bone '" + boneName + "' does not exist in active rig.");
        }

        const glm::quat normQ = glm::normalize(value);
        std::string err;
        size_t insertedIdx = 0;
        const bool ok = m_ClipDoc.Modify("Insert Rotation Key", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, boneName);
            if (!ch) {
                AnimationChannel newCh;
                newCh.BoneName = boneName;
                if (m_Skeleton) newCh.BoneIndex = m_Skeleton->FindBoneIndex(boneName);
                def.Channels.push_back(std::move(newCh));
                ch = &def.Channels.back();
            }
            if (HasTimeCollision(ch->Rotations, time)) {
                err = "Rotation key collides with an existing key timestamp.";
                return false;
            }
            Keyframe<glm::quat> k;
            k.TimeStamp = std::clamp(time, 0.0f, def.Duration);
            k.Value = normQ;
            auto it = std::upper_bound(ch->Rotations.begin(), ch->Rotations.end(), k.TimeStamp,
                [](float t, const Keyframe<glm::quat>& existing) { return t < existing.TimeStamp; });
            insertedIdx = static_cast<size_t>(it - ch->Rotations.begin());
            ch->Rotations.insert(it, k);
            if (ch->RotationsInterpolation == AnimationInterpolation::CubicSpline && ch->Rotations.size() < 2) {
                ch->RotationsInterpolation = AnimationInterpolation::Linear;
            }
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed inserting rotation key." : err);

        m_SelectedBoneName = boneName;
        m_RevealedBoneTrack = boneName;
        SelectKey({ ClipTrackKind::Rotation, boneName, insertedIdx }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::InsertScaleKey(const std::string& boneName, float time, const glm::vec3& value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (boneName.empty()) return fail("Bone name cannot be empty.");
        if (!std::isfinite(time) || time < 0.0f || time > m_ClipDoc.GetDefinition().Duration + 1e-5f) {
            return fail("Scale key time is out of range [0, Duration].");
        }
        if (!IsFiniteVec3(value)) return fail("Scale key contains non-finite values.");
        if (m_Skeleton && m_Skeleton->FindBoneIndex(boneName) < 0) {
            return fail("Bone '" + boneName + "' does not exist in active rig.");
        }

        std::string err;
        size_t insertedIdx = 0;
        const bool ok = m_ClipDoc.Modify("Insert Scale Key", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, boneName);
            if (!ch) {
                AnimationChannel newCh;
                newCh.BoneName = boneName;
                if (m_Skeleton) newCh.BoneIndex = m_Skeleton->FindBoneIndex(boneName);
                def.Channels.push_back(std::move(newCh));
                ch = &def.Channels.back();
            }
            if (HasTimeCollision(ch->Scales, time)) {
                err = "Scale key collides with an existing key timestamp.";
                return false;
            }
            Keyframe<glm::vec3> k;
            k.TimeStamp = std::clamp(time, 0.0f, def.Duration);
            k.Value = value;
            auto it = std::upper_bound(ch->Scales.begin(), ch->Scales.end(), k.TimeStamp,
                [](float t, const Keyframe<glm::vec3>& existing) { return t < existing.TimeStamp; });
            insertedIdx = static_cast<size_t>(it - ch->Scales.begin());
            ch->Scales.insert(it, k);
            if (ch->ScalesInterpolation == AnimationInterpolation::CubicSpline && ch->Scales.size() < 2) {
                ch->ScalesInterpolation = AnimationInterpolation::Linear;
            }
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed inserting scale key." : err);

        m_SelectedBoneName = boneName;
        m_RevealedBoneTrack = boneName;
        SelectKey({ ClipTrackKind::Scale, boneName, insertedIdx }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::AddFloatCurve(const std::string& name, AnimationInterpolation interp, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (name.empty()) return fail("Float curve name cannot be empty.");
        AnimationFloatCurve curve;
        curve.Id = GenerateAnimationId();
        curve.Name = name;
        curve.Interpolation = interp;
        if (!m_ClipDoc.AddCurve(curve)) {
            return fail("Float curve '" + name + "' already exists or is invalid.");
        }
        m_ActiveCurveName = name;
        m_SelectedCurveKeyIndex = -1;
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::InsertFloatCurveKey(const std::string& curveName, float time, float value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (curveName.empty()) return fail("Float curve name cannot be empty.");
        if (!std::isfinite(time) || time < 0.0f || time > m_ClipDoc.GetDefinition().Duration + 1e-5f) {
            return fail("Float curve key time is out of range [0, Duration].");
        }
        if (!std::isfinite(value)) return fail("Float curve key value must be finite.");

        std::string err;
        size_t insertedIdx = 0;
        const bool ok = m_ClipDoc.Modify("Insert Float Curve Key", [&](AnimationClipDefinition& def) {
            auto* curve = FindMutableCurve(def, curveName);
            if (!curve) {
                err = "Float curve '" + curveName + "' not found.";
                return false;
            }
            if (HasTimeCollision(curve->Keys, time)) {
                err = "Float curve key collides with an existing key timestamp.";
                return false;
            }
            Keyframe<float> k;
            k.TimeStamp = std::clamp(time, 0.0f, def.Duration);
            k.Value = value;
            auto it = std::upper_bound(curve->Keys.begin(), curve->Keys.end(), k.TimeStamp,
                [](float t, const Keyframe<float>& existing) { return t < existing.TimeStamp; });
            insertedIdx = static_cast<size_t>(it - curve->Keys.begin());
            curve->Keys.insert(it, k);
            if (curve->Interpolation == AnimationInterpolation::CubicSpline && curve->Keys.size() < 2) {
                curve->Interpolation = AnimationInterpolation::Linear;
            }
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed inserting float curve key." : err);

        m_ActiveCurveName = curveName;
        m_SelectedCurveKeyIndex = static_cast<int>(insertedIdx);
        SelectKey({ ClipTrackKind::FloatCurve, curveName, insertedIdx }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::EditFloatCurveKey(const std::string& curveName,
                                                 size_t keyIndex,
                                                 float time,
                                                 float value,
                                                 float inTangent,
                                                 float outTangent,
                                                 std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (!std::isfinite(time) || time < 0.0f || time > m_ClipDoc.GetDefinition().Duration + 1e-5f) {
            return fail("Float curve key time is out of range [0, Duration].");
        }
        if (!std::isfinite(value) || !std::isfinite(inTangent) || !std::isfinite(outTangent)) {
            return fail("Float curve key value/tangents must be finite.");
        }

        std::string err;
        size_t finalIdx = keyIndex;
        const bool ok = m_ClipDoc.Modify("Edit Float Curve Key", [&](AnimationClipDefinition& def) {
            auto* curve = FindMutableCurve(def, curveName);
            if (!curve || keyIndex >= curve->Keys.size()) {
                err = "Float curve key not found.";
                return false;
            }
            if (HasTimeCollision(curve->Keys, time, keyIndex)) {
                err = "Float curve key time collides with an existing key.";
                return false;
            }
            Keyframe<float> edited = curve->Keys[keyIndex];
            edited.TimeStamp = std::clamp(time, 0.0f, def.Duration);
            edited.Value = value;
            edited.InTangent.x = inTangent;
            edited.OutTangent.x = outTangent;
            curve->Keys.erase(curve->Keys.begin() + static_cast<ptrdiff_t>(keyIndex));
            auto it = std::upper_bound(curve->Keys.begin(), curve->Keys.end(), edited.TimeStamp,
                [](float t, const Keyframe<float>& existing) { return t < existing.TimeStamp; });
            finalIdx = static_cast<size_t>(it - curve->Keys.begin());
            curve->Keys.insert(it, edited);
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed editing float curve key." : err);

        m_ActiveCurveName = curveName;
        m_SelectedCurveKeyIndex = static_cast<int>(finalIdx);
        SelectKey({ ClipTrackKind::FloatCurve, curveName, finalIdx }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::InsertEvent(const AnimationEventDefinition& ev, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        AnimationEventDefinition item = ev;
        if (item.Id.empty()) item.Id = GenerateAnimationId();
        if (item.Name.empty()) return fail("Event name cannot be empty.");
        std::vector<std::string> errs;
        if (!item.Validate(m_ClipDoc.GetDefinition().Duration, &errs)) {
            return fail(errs.empty() ? "Invalid animation event." : errs.front());
        }
        if (!m_ClipDoc.AddEvent(item)) {
            return fail("Failed adding event (duplicate ID or invalid state).");
        }
        SelectKey({ ClipTrackKind::Event, "Events", m_ClipDoc.GetDefinition().Events.size() - 1 }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::InsertSyncMarker(const SyncMarkerDefinition& marker, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        SyncMarkerDefinition item = marker;
        if (item.Id.empty()) item.Id = GenerateAnimationId();
        if (item.Name.empty()) return fail("SyncMarker name cannot be empty.");
        std::vector<std::string> errs;
        if (!item.Validate(m_ClipDoc.GetDefinition().Duration, &errs)) {
            return fail(errs.empty() ? "Invalid sync marker." : errs.front());
        }
        if (!m_ClipDoc.AddSyncMarker(item)) {
            return fail("Failed adding SyncMarker (duplicate ID or invalid state).");
        }
        SelectKey({ ClipTrackKind::SyncMarker, "SyncMarkers", m_ClipDoc.GetDefinition().SyncMarkers.size() - 1 }, false);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::EditSelectedVec3Key(const glm::vec3& value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (m_SelectedKeys.empty()) return fail("No key selected.");
        if (!IsFiniteVec3(value)) return fail("Edited vector value must be finite.");
        const ClipKeyRef primary = m_SelectedKeys.front();
        if (primary.TrackKind != ClipTrackKind::Position && primary.TrackKind != ClipTrackKind::Scale) {
            return fail("Selected key is not a Position or Scale key.");
        }
        std::string err;
        const bool ok = m_ClipDoc.Modify("Edit Vector Key", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, primary.TrackName);
            if (!ch) return false;
            auto& vec = (primary.TrackKind == ClipTrackKind::Position) ? ch->Positions : ch->Scales;
            if (primary.KeyIndex >= vec.size()) return false;
            vec[primary.KeyIndex].Value = value;
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed editing vector key." : err);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::EditSelectedQuatKey(const glm::quat& value, std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (m_SelectedKeys.empty()) return fail("No key selected.");
        if (!IsValidQuat(value)) return fail("Edited quaternion must be finite and non-zero.");
        const ClipKeyRef primary = m_SelectedKeys.front();
        if (primary.TrackKind != ClipTrackKind::Rotation) return fail("Selected key is not a Rotation key.");
        const glm::quat normQ = glm::normalize(value);
        std::string err;
        const bool ok = m_ClipDoc.Modify("Edit Rotation Key", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, primary.TrackName);
            if (!ch || primary.KeyIndex >= ch->Rotations.size()) return false;
            ch->Rotations[primary.KeyIndex].Value = normQ;
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed editing rotation key." : err);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::EditSelectedFloatCurveKey(float value, float inTangent, float outTangent, std::string* outError) {
        if (m_SelectedKeys.empty()) {
            if (outError) *outError = "No key selected.";
            return false;
        }
        const ClipKeyRef primary = m_SelectedKeys.front();
        if (primary.TrackKind != ClipTrackKind::FloatCurve) {
            if (outError) *outError = "Selected key is not a FloatCurve key.";
            return false;
        }
        const auto* curve = FindConstCurve(m_ClipDoc.GetDefinition(), primary.TrackName);
        if (!curve || primary.KeyIndex >= curve->Keys.size()) {
            if (outError) *outError = "Selected curve key is invalid.";
            return false;
        }
        return EditFloatCurveKey(primary.TrackName, primary.KeyIndex, curve->Keys[primary.KeyIndex].TimeStamp, value, inTangent, outTangent, outError);
    }

    bool AnimationStudioPanel::SetTrackInterpolation(const std::string& boneName,
                                                     ClipTrackKind kind,
                                                     AnimationInterpolation interp,
                                                     std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (kind != ClipTrackKind::Position && kind != ClipTrackKind::Rotation && kind != ClipTrackKind::Scale) {
            return fail("Track interpolation requires Position, Rotation, or Scale track kind.");
        }
        std::string err;
        const bool ok = m_ClipDoc.Modify("Set Track Interpolation", [&](AnimationClipDefinition& def) {
            auto* ch = FindMutableChannel(def, boneName);
            if (!ch) {
                err = "Channel '" + boneName + "' not found.";
                return false;
            }
            if (kind == ClipTrackKind::Position) {
                if (interp == AnimationInterpolation::CubicSpline && ch->Positions.size() == 1) {
                    err = "CubicSpline requires at least two position keys.";
                    return false;
                }
                ch->PositionsInterpolation = interp;
            } else if (kind == ClipTrackKind::Rotation) {
                if (interp == AnimationInterpolation::CubicSpline && ch->Rotations.size() == 1) {
                    err = "CubicSpline requires at least two rotation keys.";
                    return false;
                }
                ch->RotationsInterpolation = interp;
            } else {
                if (interp == AnimationInterpolation::CubicSpline && ch->Scales.size() == 1) {
                    err = "CubicSpline requires at least two scale keys.";
                    return false;
                }
                ch->ScalesInterpolation = interp;
            }
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed setting track interpolation." : err);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetFloatCurveInterpolation(const std::string& curveName,
                                                          AnimationInterpolation interp,
                                                          std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        std::string err;
        const bool ok = m_ClipDoc.Modify("Set FloatCurve Interpolation", [&](AnimationClipDefinition& def) {
            auto* c = FindMutableCurve(def, curveName);
            if (!c) {
                err = "Float curve '" + curveName + "' not found.";
                return false;
            }
            if (interp == AnimationInterpolation::CubicSpline && c->Keys.size() == 1) {
                err = "CubicSpline requires at least two curve keys.";
                return false;
            }
            c->Interpolation = interp;
            return true;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed setting curve interpolation." : err);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DeleteSelectedKeys(std::string* outError) {
        if (m_SelectedKeys.empty()) {
            if (outError) *outError = "No keys selected to delete.";
            return false;
        }
        std::string err;
        const bool ok = m_ClipDoc.Modify("Delete Keys", [&](AnimationClipDefinition& def) {
            std::vector<size_t> eventIdx;
            std::vector<size_t> markerIdx;
            std::unordered_map<std::string, std::vector<size_t>> curveIdx;
            std::unordered_map<std::string, std::vector<size_t>> posIdx, rotIdx, scaleIdx;

            for (const auto& ref : m_SelectedKeys) {
                switch (ref.TrackKind) {
                    case ClipTrackKind::Event:      eventIdx.push_back(ref.KeyIndex); break;
                    case ClipTrackKind::SyncMarker: markerIdx.push_back(ref.KeyIndex); break;
                    case ClipTrackKind::FloatCurve: curveIdx[ref.TrackName].push_back(ref.KeyIndex); break;
                    case ClipTrackKind::Position:   posIdx[ref.TrackName].push_back(ref.KeyIndex); break;
                    case ClipTrackKind::Rotation:   rotIdx[ref.TrackName].push_back(ref.KeyIndex); break;
                    case ClipTrackKind::Scale:      scaleIdx[ref.TrackName].push_back(ref.KeyIndex); break;
                }
            }

            EraseKeysBySortedIndices(def.Events, std::move(eventIdx));
            EraseKeysBySortedIndices(def.SyncMarkers, std::move(markerIdx));
            for (auto& [name, indices] : curveIdx) {
                if (auto* c = FindMutableCurve(def, name)) {
                    EraseKeysBySortedIndices(c->Keys, std::move(indices));
                    if (c->Interpolation == AnimationInterpolation::CubicSpline && c->Keys.size() == 1) {
                        c->Interpolation = AnimationInterpolation::Linear;
                    }
                }
            }
            for (auto& [bone, indices] : posIdx) {
                if (auto* ch = FindMutableChannel(def, bone)) {
                    EraseKeysBySortedIndices(ch->Positions, std::move(indices));
                    if (ch->PositionsInterpolation == AnimationInterpolation::CubicSpline && ch->Positions.size() == 1) {
                        ch->PositionsInterpolation = AnimationInterpolation::Linear;
                    }
                }
            }
            for (auto& [bone, indices] : rotIdx) {
                if (auto* ch = FindMutableChannel(def, bone)) {
                    EraseKeysBySortedIndices(ch->Rotations, std::move(indices));
                    if (ch->RotationsInterpolation == AnimationInterpolation::CubicSpline && ch->Rotations.size() == 1) {
                        ch->RotationsInterpolation = AnimationInterpolation::Linear;
                    }
                }
            }
            for (auto& [bone, indices] : scaleIdx) {
                if (auto* ch = FindMutableChannel(def, bone)) {
                    EraseKeysBySortedIndices(ch->Scales, std::move(indices));
                    if (ch->ScalesInterpolation == AnimationInterpolation::CubicSpline && ch->Scales.size() == 1) {
                        ch->ScalesInterpolation = AnimationInterpolation::Linear;
                    }
                }
            }
            return true;
        }, &err);
        if (!ok) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        m_SelectedKeys.clear();
        m_SelectedCurveKeyIndex = -1;
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::CopySelectedKeys(std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (m_SelectedKeys.empty()) return fail("Select one or more keys before copying.");
        const ClipTrackKind kind = m_SelectedKeys.front().TrackKind;
        for (const auto& ref : m_SelectedKeys) {
            if (ref.TrackKind != kind) {
                return fail("Copy requires selected keys of the same track type.");
            }
        }

        const auto& def = m_ClipDoc.GetDefinition();
        ClipKeyClipboard clip;
        clip.Kind = kind;
        float minTime = 1e9f;

        for (const auto& ref : m_SelectedKeys) {
            switch (kind) {
                case ClipTrackKind::Position: {
                    const auto* ch = FindConstChannel(def, ref.TrackName);
                    if (!ch || ref.KeyIndex >= ch->Positions.size()) continue;
                    const auto& k = ch->Positions[ref.KeyIndex];
                    clip.Vec3Keys.push_back(k);
                    minTime = std::min(minTime, k.TimeStamp);
                    break;
                }
                case ClipTrackKind::Scale: {
                    const auto* ch = FindConstChannel(def, ref.TrackName);
                    if (!ch || ref.KeyIndex >= ch->Scales.size()) continue;
                    const auto& k = ch->Scales[ref.KeyIndex];
                    clip.Vec3Keys.push_back(k);
                    minTime = std::min(minTime, k.TimeStamp);
                    break;
                }
                case ClipTrackKind::Rotation: {
                    const auto* ch = FindConstChannel(def, ref.TrackName);
                    if (!ch || ref.KeyIndex >= ch->Rotations.size()) continue;
                    const auto& k = ch->Rotations[ref.KeyIndex];
                    clip.QuatKeys.push_back(k);
                    minTime = std::min(minTime, k.TimeStamp);
                    break;
                }
                case ClipTrackKind::FloatCurve: {
                    const auto* c = FindConstCurve(def, ref.TrackName);
                    if (!c || ref.KeyIndex >= c->Keys.size()) continue;
                    const auto& k = c->Keys[ref.KeyIndex];
                    clip.FloatKeys.push_back(k);
                    minTime = std::min(minTime, k.TimeStamp);
                    break;
                }
                case ClipTrackKind::Event: {
                    if (ref.KeyIndex >= def.Events.size()) continue;
                    const auto& ev = def.Events[ref.KeyIndex];
                    clip.Events.push_back(ev);
                    minTime = std::min(minTime, ev.Time);
                    break;
                }
                case ClipTrackKind::SyncMarker: {
                    if (ref.KeyIndex >= def.SyncMarkers.size()) continue;
                    const auto& mk = def.SyncMarkers[ref.KeyIndex];
                    clip.SyncMarkers.push_back(mk);
                    minTime = std::min(minTime, mk.Time);
                    break;
                }
            }
        }

        if (!clip.HasData()) return fail("No valid keys resolved for copy.");
        std::sort(clip.Vec3Keys.begin(), clip.Vec3Keys.end(), [](const auto& a, const auto& b) { return a.TimeStamp < b.TimeStamp; });
        std::sort(clip.QuatKeys.begin(), clip.QuatKeys.end(), [](const auto& a, const auto& b) { return a.TimeStamp < b.TimeStamp; });
        std::sort(clip.FloatKeys.begin(), clip.FloatKeys.end(), [](const auto& a, const auto& b) { return a.TimeStamp < b.TimeStamp; });
        std::sort(clip.Events.begin(), clip.Events.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        std::sort(clip.SyncMarkers.begin(), clip.SyncMarkers.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        clip.AnchorTime = minTime;
        m_Clipboard = std::move(clip);
        m_StatusBanner = "Copied keys to clipboard";
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::PasteKeys(ClipTrackKind targetKind,
                                         const std::string& targetTrackName,
                                         float pasteTime,
                                         std::string* outError) {
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        };
        if (!m_Clipboard.HasData()) return fail("Clipboard is empty.");
        if (m_Clipboard.Kind != targetKind) return fail("Incompatible paste target track type.");
        if (!std::isfinite(pasteTime) || pasteTime < 0.0f) return fail("Invalid paste time.");

        const float shift = pasteTime - m_Clipboard.AnchorTime;
        std::string err;
        std::vector<ClipKeyRef> newSelection;

        const bool ok = m_ClipDoc.Modify("Paste Keys", [&](AnimationClipDefinition& def) {
            const float dur = def.Duration;
            auto checkTime = [&](float t) -> bool {
                if (!std::isfinite(t) || t < -1e-5f || t > dur + 1e-5f) {
                    err = "Pasted key timestamp exceeds clip duration [0, Duration].";
                    return false;
                }
                return true;
            };

            if (targetKind == ClipTrackKind::Position || targetKind == ClipTrackKind::Scale) {
                if (targetTrackName.empty()) { err = "Target bone track name is empty."; return false; }
                if (m_Skeleton && m_Skeleton->FindBoneIndex(targetTrackName) < 0) {
                    err = "Target bone '" + targetTrackName + "' not found in active rig.";
                    return false;
                }
                auto* ch = FindMutableChannel(def, targetTrackName);
                if (!ch) {
                    AnimationChannel newCh;
                    newCh.BoneName = targetTrackName;
                    if (m_Skeleton) newCh.BoneIndex = m_Skeleton->FindBoneIndex(targetTrackName);
                    def.Channels.push_back(std::move(newCh));
                    ch = &def.Channels.back();
                }
                auto& vec = (targetKind == ClipTrackKind::Position) ? ch->Positions : ch->Scales;
                for (const auto& src : m_Clipboard.Vec3Keys) {
                    const float t = std::clamp(src.TimeStamp + shift, 0.0f, dur);
                    if (!checkTime(src.TimeStamp + shift)) return false;
                    if (HasTimeCollision(vec, t)) { err = "Pasted key collides with an existing key timestamp."; return false; }
                    Keyframe<glm::vec3> k = src;
                    k.TimeStamp = t;
                    auto it = std::upper_bound(vec.begin(), vec.end(), t, [](float tv, const auto& ex) { return tv < ex.TimeStamp; });
                    const size_t idx = static_cast<size_t>(it - vec.begin());
                    vec.insert(it, k);
                    newSelection.push_back({ targetKind, targetTrackName, idx });
                }
                return true;
            }
            if (targetKind == ClipTrackKind::Rotation) {
                if (targetTrackName.empty()) { err = "Target bone track name is empty."; return false; }
                if (m_Skeleton && m_Skeleton->FindBoneIndex(targetTrackName) < 0) {
                    err = "Target bone '" + targetTrackName + "' not found in active rig.";
                    return false;
                }
                auto* ch = FindMutableChannel(def, targetTrackName);
                if (!ch) {
                    AnimationChannel newCh;
                    newCh.BoneName = targetTrackName;
                    if (m_Skeleton) newCh.BoneIndex = m_Skeleton->FindBoneIndex(targetTrackName);
                    def.Channels.push_back(std::move(newCh));
                    ch = &def.Channels.back();
                }
                for (const auto& src : m_Clipboard.QuatKeys) {
                    const float t = std::clamp(src.TimeStamp + shift, 0.0f, dur);
                    if (!checkTime(src.TimeStamp + shift)) return false;
                    if (HasTimeCollision(ch->Rotations, t)) { err = "Pasted key collides with an existing rotation key."; return false; }
                    Keyframe<glm::quat> k = src;
                    k.TimeStamp = t;
                    auto it = std::upper_bound(ch->Rotations.begin(), ch->Rotations.end(), t, [](float tv, const auto& ex) { return tv < ex.TimeStamp; });
                    const size_t idx = static_cast<size_t>(it - ch->Rotations.begin());
                    ch->Rotations.insert(it, k);
                    newSelection.push_back({ targetKind, targetTrackName, idx });
                }
                return true;
            }
            if (targetKind == ClipTrackKind::FloatCurve) {
                auto* curve = FindMutableCurve(def, targetTrackName);
                if (!curve) { err = "Target float curve '" + targetTrackName + "' not found."; return false; }
                for (const auto& src : m_Clipboard.FloatKeys) {
                    const float t = std::clamp(src.TimeStamp + shift, 0.0f, dur);
                    if (!checkTime(src.TimeStamp + shift)) return false;
                    if (HasTimeCollision(curve->Keys, t)) { err = "Pasted curve key collides with existing key."; return false; }
                    Keyframe<float> k = src;
                    k.TimeStamp = t;
                    auto it = std::upper_bound(curve->Keys.begin(), curve->Keys.end(), t, [](float tv, const auto& ex) { return tv < ex.TimeStamp; });
                    const size_t idx = static_cast<size_t>(it - curve->Keys.begin());
                    curve->Keys.insert(it, k);
                    newSelection.push_back({ targetKind, targetTrackName, idx });
                }
                return true;
            }
            if (targetKind == ClipTrackKind::Event) {
                for (const auto& src : m_Clipboard.Events) {
                    if (!checkTime(src.Time + shift)) return false;
                    AnimationEventDefinition ev = src;
                    ev.Id = GenerateAnimationId();
                    ev.Time = std::clamp(src.Time + shift, 0.0f, dur);
                    newSelection.push_back({ ClipTrackKind::Event, "Events", def.Events.size() });
                    def.Events.push_back(std::move(ev));
                }
                return true;
            }
            if (targetKind == ClipTrackKind::SyncMarker) {
                for (const auto& src : m_Clipboard.SyncMarkers) {
                    if (!checkTime(src.Time + shift)) return false;
                    SyncMarkerDefinition mk = src;
                    mk.Id = GenerateAnimationId();
                    mk.Time = std::clamp(src.Time + shift, 0.0f, dur);
                    newSelection.push_back({ ClipTrackKind::SyncMarker, "SyncMarkers", def.SyncMarkers.size() });
                    def.SyncMarkers.push_back(std::move(mk));
                }
                return true;
            }
            return false;
        }, &err);
        if (!ok) return fail(err.empty() ? "Failed pasting keys." : err);

        m_SelectedKeys = std::move(newSelection);
        m_ClipPreviewRev = 0;
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::BeginKeyDrag(std::string* outError) {
        if (m_SelectedKeys.empty()) {
            if (outError) *outError = "No keys selected for drag.";
            return false;
        }
        if (m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "Another clip edit transaction is already active.";
            return false;
        }
        m_ClipDragAnchorDef = m_ClipDoc.GetDefinition();
        m_ClipDragAnchorSelection = m_SelectedKeys;
        if (!m_ClipDoc.BeginTransaction()) {
            if (outError) *outError = "Failed to begin clip drag transaction.";
            return false;
        }
        m_ClipDragActive = true;
        m_ClipDragHadChange = false;
        m_ClipDragHasError = false;
        m_ClipDragError.clear();
        return true;
    }

    bool AnimationStudioPanel::UpdateKeyDrag(float deltaTimeSeconds, bool forceFreeMove, std::string* outError) {
        if (!m_ClipDragActive || !m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "No active key drag transaction.";
            return false;
        }
        if (!std::isfinite(deltaTimeSeconds)) {
            m_ClipDragHasError = true;
            m_ClipDragError = "Drag delta must be finite.";
            if (outError) *outError = m_ClipDragError;
            return false;
        }

        AnimationClipDefinition cand = m_ClipDragAnchorDef;
        std::vector<ClipKeyRef> newSelection = m_ClipDragAnchorSelection;
        const float dur = std::max(0.0f, cand.Duration);
        const float fps = cand.FrameRate > 0.0f ? cand.FrameRate : 30.0f;

        auto computeTargetTime = [&](float baseTime, float& outTime, std::string& errMsg) -> bool {
            float t = baseTime + deltaTimeSeconds;
            if (m_TimelineSnap && !forceFreeMove && std::abs(deltaTimeSeconds) > 1e-6f) {
                t = std::round(t * fps) / fps;
            }
            if (t >= -1e-5f && t < 0.0f) t = 0.0f;
            if (t <= dur + 1e-5f && t > dur) t = dur;
            if (!std::isfinite(t) || t < 0.0f || t > dur) {
                errMsg = "Dragged key time is outside clip duration [0, Duration].";
                return false;
            }
            outTime = t;
            return true;
        };

        auto shiftKeyframeTrack = [&](auto& keys, ClipTrackKind kind, const std::string& trackName, std::string& errMsg) -> bool {
            std::vector<size_t> selAnchorIndices;
            std::vector<bool> movedMask(keys.size(), false);
            for (size_t s = 0; s < m_ClipDragAnchorSelection.size(); ++s) {
                const auto& ref = m_ClipDragAnchorSelection[s];
                if (ref.TrackKind == kind && ref.TrackName == trackName && ref.KeyIndex < keys.size()) {
                    movedMask[ref.KeyIndex] = true;
                    selAnchorIndices.push_back(s);
                }
            }
            if (selAnchorIndices.empty()) return true;

            using KeyValueT = typename std::decay_t<decltype(keys)>::value_type;
            std::vector<std::pair<size_t, KeyValueT>> tagged;
            tagged.reserve(keys.size());
            std::vector<float> unmovedTimes;
            std::vector<float> movedTimes;
            for (size_t i = 0; i < keys.size(); ++i) {
                auto k = keys[i];
                if (movedMask[i]) {
                    float newT = k.TimeStamp;
                    if (!computeTargetTime(k.TimeStamp, newT, errMsg)) return false;
                    k.TimeStamp = newT;
                    movedTimes.push_back(newT);
                } else {
                    unmovedTimes.push_back(k.TimeStamp);
                }
                tagged.emplace_back(i, k);
            }
            for (float mt : movedTimes) {
                for (float ut : unmovedTimes) {
                    if (std::abs(mt - ut) <= kKeyTimeCollisionEps) {
                        errMsg = "Dragged key collides with an unselected keyframe.";
                        return false;
                    }
                }
            }
            std::sort(movedTimes.begin(), movedTimes.end());
            for (size_t i = 1; i < movedTimes.size(); ++i) {
                if (std::abs(movedTimes[i] - movedTimes[i - 1]) <= kKeyTimeCollisionEps) {
                    errMsg = "Multiple dragged keys collapse onto the same timestamp.";
                    return false;
                }
            }

            std::sort(tagged.begin(), tagged.end(), [](const auto& a, const auto& b) {
                return a.second.TimeStamp < b.second.TimeStamp;
            });
            for (size_t newIdx = 0; newIdx < tagged.size(); ++newIdx) {
                keys[newIdx] = tagged[newIdx].second;
                if (movedMask[tagged[newIdx].first]) {
                    for (size_t s : selAnchorIndices) {
                        if (m_ClipDragAnchorSelection[s].KeyIndex == tagged[newIdx].first) {
                            newSelection[s].KeyIndex = newIdx;
                        }
                    }
                }
            }
            return true;
        };

        std::string errMsg;
        bool ok = true;
        for (auto& ch : cand.Channels) {
            if (!shiftKeyframeTrack(ch.Positions, ClipTrackKind::Position, ch.BoneName, errMsg) ||
                !shiftKeyframeTrack(ch.Rotations, ClipTrackKind::Rotation, ch.BoneName, errMsg) ||
                !shiftKeyframeTrack(ch.Scales, ClipTrackKind::Scale, ch.BoneName, errMsg)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            for (auto& curve : cand.Curves) {
                if (!shiftKeyframeTrack(curve.Keys, ClipTrackKind::FloatCurve, curve.Name, errMsg)) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok) {
            for (size_t s = 0; s < m_ClipDragAnchorSelection.size(); ++s) {
                const auto& ref = m_ClipDragAnchorSelection[s];
                if (ref.TrackKind == ClipTrackKind::Event && ref.KeyIndex < cand.Events.size()) {
                    float newT = cand.Events[ref.KeyIndex].Time;
                    if (!computeTargetTime(cand.Events[ref.KeyIndex].Time, newT, errMsg)) { ok = false; break; }
                    cand.Events[ref.KeyIndex].Time = newT;
                } else if (ref.TrackKind == ClipTrackKind::SyncMarker && ref.KeyIndex < cand.SyncMarkers.size()) {
                    float newT = cand.SyncMarkers[ref.KeyIndex].Time;
                    if (!computeTargetTime(cand.SyncMarkers[ref.KeyIndex].Time, newT, errMsg)) { ok = false; break; }
                    cand.SyncMarkers[ref.KeyIndex].Time = newT;
                }
            }
        }

        if (!ok) {
            m_ClipDragHasError = true;
            m_ClipDragError = errMsg;
            if (outError) *outError = errMsg;
            return false;
        }

        m_ClipDragHasError = false;
        m_ClipDragError.clear();
        m_ClipDragHadChange = !(cand == m_ClipDragAnchorDef);
        if (auto* tx = m_ClipDoc.GetTransactionCandidate()) {
            *tx = std::move(cand);
        }
        m_SelectedKeys = std::move(newSelection);
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        return true;
    }

    bool AnimationStudioPanel::EndKeyDrag(const std::string& label, std::string* outError) {
        if (!m_ClipDragActive || !m_ClipDoc.IsInTransaction()) {
            if (outError) *outError = "No active key drag transaction.";
            return false;
        }
        if (m_ClipDragHasError) {
            const std::string err = m_ClipDragError.empty() ? "Invalid key drag state." : m_ClipDragError;
            CancelKeyDrag();
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        std::string err;
        const bool committed = m_ClipDoc.CommitTransaction(label, &err);
        if (!committed) {
            m_SelectedKeys = m_ClipDragAnchorSelection;
            m_ClipDoc.CancelTransaction();
            m_ClipDragActive = false;
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            return false;
        }
        m_ClipDragActive = false;
        m_ClipPreviewRev = 0;
        RepairClipKeySelection();
        if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
        m_StatusIsError = false;
        return true;
    }


} // namespace Kite
