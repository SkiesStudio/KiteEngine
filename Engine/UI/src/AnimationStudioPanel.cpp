#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/Components.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/EditorIcons.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/EditorWidgets.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/Path.hpp>
#include <Axle/PlatformUtils.hpp>
#include <Axle/RenderBackendPolicy.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneRenderBridge.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Axle {
namespace {

    bool ConfigureHeadlessPreviewTargets(
        std::shared_ptr<RHI::RHIViewTargets>& targets,
        uint32_t width,
        uint32_t height,
        const SceneRenderSettings& settings,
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
        targetInput.WantsSubsurface = false;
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

    SceneRenderSettings BuildStudioPreviewSettings(const SceneRenderSettings& hostSettings,
                                                   bool hasHostSettings,
                                                   bool matchHost,
                                                   bool wireframe) {
        SceneRenderSettings s;
        if (matchHost && hasHostSettings) {
            s = hostSettings;
        }
        s.Wireframe = wireframe;
        s.EnableShadows = false;
        s.EnableSkybox = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableBloom = false;
        s.EnableVolumetricFog = false;
        s.EnableDDGI = false;
        s.EnableTAA = false;
        s.EnableSubsurfaceScattering = false;
        s.MSAASamples = 1;
        s.ClearColor = glm::vec4(0.08f, 0.10f, 0.13f, 1.0f);
        return s;
    }

    std::filesystem::path ResolveRefToAbsolute(const std::string& ref, const std::string& ownerPath) {
        if (ref.empty()) return {};
        const std::string resolved = ResolveAnimationReference(ref, ownerPath);
        if (!resolved.empty()) return PathFromUtf8(resolved);
        return FileSystem::ResolveAssetPath(PathFromUtf8(ref));
    }

    std::shared_ptr<AnimationClip> BuildRuntimeClipFromDef(const AnimationClipDefinition& def,
                                                           const std::shared_ptr<const Skeleton>& skeleton) {
        auto clip = std::make_shared<AnimationClip>(
            def.Name.empty() ? "PreviewClip" : def.Name,
            std::max(0.001f, def.Duration),
            def.FrameRate > 0.0f ? def.FrameRate : 30.0f);
        for (const auto& ch : def.Channels) {
            clip->AddChannel(ch);
        }
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        std::vector<std::string> errs;
        clip->RebuildDerivedData(skeleton.get(), &errs);
        return clip;
    }

    void BuildSingleClipPreviewProgramAndAnimator(
        const AnimationClipDefinition& def,
        const std::shared_ptr<const Skeleton>& skel,
        const SkeletonDefinition& skelDef,
        const std::filesystem::path& skelPath,
        const std::shared_ptr<const AnimationClip>& runtimeClip,
        bool looping,
        std::shared_ptr<const CompiledControllerProgram>& outProgram,
        std::shared_ptr<Animator>& outAnimator) {
        outProgram.reset();
        outAnimator.reset();
        if (!skel || !runtimeClip) return;

        std::string skelRef = def.SkeletonRef;
        if (skelRef.empty() && !skelPath.empty()) {
            if (!FileSystem::MakeAssetReference(skelPath, skelRef)) {
                skelRef = PathToUtf8(skelPath);
            }
        }
        if (skelRef.empty()) skelRef = "studio_preview_skel";

        AnimatorControllerDefinition singleCtrl;
        singleCtrl.SchemaVersion = 1;
        singleCtrl.Id = "studio_clip_preview_ctrl";
        singleCtrl.Name = "StudioClipPreview";
        singleCtrl.SkeletonRef = skelRef;
        singleCtrl.CompatibilitySignature = !skelDef.CompatibilitySignature.empty()
            ? skelDef.CompatibilitySignature
            : SkeletonDefinition::ComputeSignature(skel->GetBones());

        StateDefinition st;
        st.Id = "studio_clip_state";
        st.Name = "PreviewClip";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "__studio_preview_clip__";
        st.SpeedMultiplier = 1.0f;
        st.Loop = looping;
        singleCtrl.EntryStateId = st.Id;
        singleCtrl.States.push_back(st);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips;
        clips["__studio_preview_clip__"] = runtimeClip;
        std::string diag;
        outProgram = CompiledControllerProgram::Compile(singleCtrl, skel, clips, &diag);
        if (!outProgram) return;

        auto sm = std::make_shared<AnimationStateMachine>("StudioClipSM");
        sm->BindCompiledProgram(outProgram);
        outAnimator = std::make_shared<Animator>(skel);
        outAnimator->SetStateMachine(sm);
    }

    std::string NormalizeRetargetJointName(std::string_view raw) {
        const size_t colon = raw.rfind(':');
        if (colon != std::string_view::npos) {
            raw.remove_prefix(colon + 1);
        }
        std::string low;
        low.reserve(raw.size());
        for (const char ch : raw) {
            const unsigned char uc = static_cast<unsigned char>(ch);
            if (std::isalnum(uc)) {
                low.push_back(static_cast<char>(std::tolower(uc)));
            }
        }
        if (low.size() > 3 && (low.rfind("src", 0) == 0 || low.rfind("tgt", 0) == 0)) {
            low.erase(0, 3);
        } else if (low.size() > 6 && (low.rfind("source", 0) == 0 || low.rfind("target", 0) == 0)) {
            low.erase(0, 6);
        }
        return low;
    }

    int DetectJointSide(std::string_view raw) {
        std::string low;
        low.reserve(raw.size());
        for (const char ch : raw) {
            low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        if (low.find("left") != std::string::npos || low.ends_with("_l") || low.ends_with(".l") ||
            low.rfind("l_", 0) == 0 || (low.size() >= 2 && low.back() == 'l' && std::isupper(static_cast<unsigned char>(raw.back())))) {
            return -1;
        }
        if (low.find("right") != std::string::npos || low.ends_with("_r") || low.ends_with(".r") ||
            low.rfind("r_", 0) == 0 || (low.size() >= 2 && low.back() == 'r' && std::isupper(static_cast<unsigned char>(raw.back())))) {
            return 1;
        }
        return 0;
    }

    RetargetChainRole InferRetargetChainRole(std::string_view raw) {
        const std::string norm = NormalizeRetargetJointName(raw);
        const int side = DetectJointSide(raw);
        if (norm.find("root") != std::string::npos || norm.find("hips") != std::string::npos ||
            norm.find("pelvis") != std::string::npos) {
            return RetargetChainRole::Root;
        }
        if (norm.find("spine") != std::string::npos || norm.find("chest") != std::string::npos ||
            norm.find("torso") != std::string::npos) {
            return RetargetChainRole::Spine;
        }
        if (norm.find("head") != std::string::npos || norm.find("neck") != std::string::npos) {
            return RetargetChainRole::Head;
        }
        if (norm.find("arm") != std::string::npos || norm.find("shoulder") != std::string::npos ||
            norm.find("clavicle") != std::string::npos || norm.find("hand") != std::string::npos ||
            norm.find("wrist") != std::string::npos || norm.find("elbow") != std::string::npos) {
            if (side < 0) return RetargetChainRole::ArmLeft;
            if (side > 0) return RetargetChainRole::ArmRight;
            return RetargetChainRole::Auxiliary;
        }
        if (norm.find("leg") != std::string::npos || norm.find("thigh") != std::string::npos ||
            norm.find("calf") != std::string::npos || norm.find("shin") != std::string::npos ||
            norm.find("foot") != std::string::npos || norm.find("toe") != std::string::npos ||
            norm.find("knee") != std::string::npos || norm.find("ankle") != std::string::npos) {
            if (side < 0) return RetargetChainRole::LegLeft;
            if (side > 0) return RetargetChainRole::LegRight;
            return RetargetChainRole::Auxiliary;
        }
        return RetargetChainRole::Auxiliary;
    }

    const char* RetargetStrictnessLabel(RetargetTransformStrictness s) noexcept {
        return s == RetargetTransformStrictness::StrictRotationOnly
            ? "StrictRotationOnly"
            : "PreserveTargetOffsets";
    }

    const char* RetargetRootPolicyLabel(RetargetRootTranslationPolicy p) noexcept {
        switch (p) {
            case RetargetRootTranslationPolicy::InPlace:             return "InPlace";
            case RetargetRootTranslationPolicy::TransferScaled:      return "TransferScaled";
            case RetargetRootTranslationPolicy::TransferProportional:return "TransferProportional";
        }
        return "TransferProportional";
    }

    const char* RetargetChainRoleLabel(RetargetChainRole r) noexcept {
        switch (r) {
            case RetargetChainRole::None:      return "None";
            case RetargetChainRole::Root:      return "Root";
            case RetargetChainRole::Spine:     return "Spine";
            case RetargetChainRole::Head:      return "Head";
            case RetargetChainRole::ArmLeft:   return "ArmLeft";
            case RetargetChainRole::ArmRight:  return "ArmRight";
            case RetargetChainRole::LegLeft:   return "LegLeft";
            case RetargetChainRole::LegRight:  return "LegRight";
            case RetargetChainRole::Auxiliary: return "Auxiliary";
        }
        return "None";
    }

    void AppendWireAABB(std::vector<RenderDebugLine>& outLines,
                        const glm::mat4& xform,
                        const glm::vec3& bMin,
                        const glm::vec3& bMax,
                        const glm::vec4& color) {
        const glm::vec3 c[8] = {
            glm::vec3(bMin.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMax.y, bMax.z),
            glm::vec3(bMin.x, bMax.y, bMax.z)
        };
        glm::vec3 w[8];
        for (int i = 0; i < 8; ++i) {
            w[i] = glm::vec3(xform * glm::vec4(c[i], 1.0f));
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : kEdges) {
            outLines.push_back({ nullptr, w[e[0]], w[e[1]], color });
        }
    }

    void AppendWireCross(std::vector<RenderDebugLine>& outLines,
                         const glm::vec3& center,
                         float halfExtent,
                         const glm::vec4& color) {
        outLines.push_back({ nullptr, center - glm::vec3(halfExtent, 0, 0), center + glm::vec3(halfExtent, 0, 0), color });
        outLines.push_back({ nullptr, center - glm::vec3(0, halfExtent, 0), center + glm::vec3(0, halfExtent, 0), color });
        outLines.push_back({ nullptr, center - glm::vec3(0, 0, halfExtent), center + glm::vec3(0, 0, halfExtent), color });
    }

    void AppendWireTriad(std::vector<RenderDebugLine>& outLines,
                         const glm::mat4& xform,
                         float axisLen) {
        const glm::vec3 origin = glm::vec3(xform[3]);
        const glm::vec3 axX = glm::vec3(xform * glm::vec4(axisLen, 0, 0, 1));
        const glm::vec3 axY = glm::vec3(xform * glm::vec4(0, axisLen, 0, 1));
        const glm::vec3 axZ = glm::vec3(xform * glm::vec4(0, 0, axisLen, 1));
        outLines.push_back({ nullptr, origin, axX, glm::vec4(0.95f, 0.25f, 0.25f, 1.0f) });
        outLines.push_back({ nullptr, origin, axY, glm::vec4(0.25f, 0.95f, 0.25f, 1.0f) });
        outLines.push_back({ nullptr, origin, axZ, glm::vec4(0.25f, 0.55f, 0.95f, 1.0f) });
    }

    struct SegmentDist2D {
        float DistancePx = 1e9f;
        float T = 0.0f;
    };

    SegmentDist2D DistancePointToSegment2D(const glm::vec2& p, const glm::vec2& a, const glm::vec2& b) {
        const glm::vec2 ab = b - a;
        const float lenSq = glm::dot(ab, ab);
        if (!std::isfinite(lenSq) || lenSq <= 1e-8f) {
            return { glm::length(p - a), 0.0f };
        }
        const float t = std::clamp(glm::dot(p - a, ab) / lenSq, 0.0f, 1.0f);
        const glm::vec2 closest = a + ab * t;
        return { glm::length(p - closest), t };
    }

    constexpr float kKeyTimeCollisionEps = 1e-4f;

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool IsValidQuat(const glm::quat& q) {
        return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) &&
               glm::dot(q, q) >= 1e-6f;
    }

    const char* InterpolationLabel(AnimationInterpolation mode) noexcept {
        switch (mode) {
            case AnimationInterpolation::Step:        return "Step";
            case AnimationInterpolation::Linear:      return "Linear";
            case AnimationInterpolation::CubicSpline: return "CubicSpline";
            case AnimationInterpolation::StepNext:    return "StepNext";
        }
        return "Linear";
    }

    struct DopeSheetRow {
        ClipTrackKind Kind = ClipTrackKind::Position;
        std::string TrackName;
        std::string Label;
    };

    std::vector<DopeSheetRow> BuildDopeSheetRows(const AnimationClipDefinition& def) {
        std::vector<DopeSheetRow> rows;
        rows.push_back({ ClipTrackKind::Event, "Events", "Events" });
        rows.push_back({ ClipTrackKind::SyncMarker, "SyncMarkers", "SyncMarkers" });
        for (const auto& curve : def.Curves) {
            rows.push_back({ ClipTrackKind::FloatCurve, curve.Name, "Curve: " + curve.Name });
        }
        for (const auto& ch : def.Channels) {
            rows.push_back({ ClipTrackKind::Position, ch.BoneName, ch.BoneName + " [Pos]" });
            rows.push_back({ ClipTrackKind::Rotation, ch.BoneName, ch.BoneName + " [Rot]" });
            rows.push_back({ ClipTrackKind::Scale,    ch.BoneName, ch.BoneName + " [Scale]" });
        }
        return rows;
    }

    AnimationChannel* FindMutableChannel(AnimationClipDefinition& def, const std::string& boneName) {
        for (auto& ch : def.Channels) {
            if (ch.BoneName == boneName) return &ch;
        }
        return nullptr;
    }

    const AnimationChannel* FindConstChannel(const AnimationClipDefinition& def, const std::string& boneName) {
        for (const auto& ch : def.Channels) {
            if (ch.BoneName == boneName) return &ch;
        }
        return nullptr;
    }

    AnimationFloatCurve* FindMutableCurve(AnimationClipDefinition& def, const std::string& curveName) {
        for (auto& c : def.Curves) {
            if (c.Name == curveName || c.Id == curveName) return &c;
        }
        return nullptr;
    }

    const AnimationFloatCurve* FindConstCurve(const AnimationClipDefinition& def, const std::string& curveName) {
        for (const auto& c : def.Curves) {
            if (c.Name == curveName || c.Id == curveName) return &c;
        }
        return nullptr;
    }

    template<typename T>
    bool HasTimeCollision(const std::vector<Keyframe<T>>& keys, float t, size_t skipIndex = size_t(-1)) {
        for (size_t i = 0; i < keys.size(); ++i) {
            if (i == skipIndex) continue;
            if (std::abs(keys[i].TimeStamp - t) <= kKeyTimeCollisionEps) return true;
        }
        return false;
    }

    bool TryGetClipKeyTime(const AnimationClipDefinition& def, const ClipKeyRef& ref, float& outTime) {
        switch (ref.TrackKind) {
            case ClipTrackKind::Event:
                if (ref.KeyIndex >= def.Events.size()) return false;
                outTime = def.Events[ref.KeyIndex].Time;
                return true;
            case ClipTrackKind::SyncMarker:
                if (ref.KeyIndex >= def.SyncMarkers.size()) return false;
                outTime = def.SyncMarkers[ref.KeyIndex].Time;
                return true;
            case ClipTrackKind::FloatCurve: {
                const auto* c = FindConstCurve(def, ref.TrackName);
                if (!c || ref.KeyIndex >= c->Keys.size()) return false;
                outTime = c->Keys[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Position: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Positions.size()) return false;
                outTime = ch->Positions[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Rotation: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Rotations.size()) return false;
                outTime = ch->Rotations[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Scale: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Scales.size()) return false;
                outTime = ch->Scales[ref.KeyIndex].TimeStamp;
                return true;
            }
        }
        return false;
    }

    template<typename KeyT>
    void EraseKeysBySortedIndices(std::vector<KeyT>& vec, std::vector<size_t> indicesDesc) {
        std::sort(indicesDesc.begin(), indicesDesc.end(), std::greater<size_t>());
        indicesDesc.erase(std::unique(indicesDesc.begin(), indicesDesc.end()), indicesDesc.end());
        for (size_t idx : indicesDesc) {
            if (idx < vec.size()) {
                vec.erase(vec.begin() + static_cast<ptrdiff_t>(idx));
            }
        }
    }

    const char* ParamTypeLabel(AnimatorParameterType t) noexcept {
        switch (t) {
            case AnimatorParameterType::Float:   return "Float";
            case AnimatorParameterType::Int:     return "Int";
            case AnimatorParameterType::Bool:    return "Bool";
            case AnimatorParameterType::Trigger: return "Trigger";
        }
        return "Float";
    }

    const char* StateNodeTypeLabel(AnimationNodeType t) noexcept {
        switch (t) {
            case AnimationNodeType::Clip:         return "Clip";
            case AnimationNodeType::BlendSpace1D: return "BlendSpace1D";
            case AnimationNodeType::BlendSpace2D: return "BlendSpace2D";
        }
        return "Clip";
    }

    const char* BlendModeLabel(TransitionBlendMode m) noexcept {
        return (m == TransitionBlendMode::Inertialize) ? "Inertialize" : "Crossfade";
    }

    const char* ConditionOpLabel(ConditionOperator op) noexcept {
        switch (op) {
            case ConditionOperator::AlwaysTrue:     return "AlwaysTrue";
            case ConditionOperator::Greater:        return ">";
            case ConditionOperator::Less:           return "<";
            case ConditionOperator::GreaterOrEqual: return ">=";
            case ConditionOperator::LessOrEqual:    return "<=";
            case ConditionOperator::Equal:          return "==";
            case ConditionOperator::NotEqual:       return "!=";
            case ConditionOperator::IsTrue:         return "IsTrue";
            case ConditionOperator::IsFalse:        return "IsFalse";
            case ConditionOperator::Triggered:      return "Triggered";
        }
        return "AlwaysTrue";
    }

    const char* LayerModeLabel(AnimationLayerMode m) noexcept {
        return (m == AnimationLayerMode::Additive) ? "Additive" : "Override";
    }

    std::string ToPreferredAssetRef(const std::filesystem::path& p) {
        std::string ref;
        if (FileSystem::MakeAssetReference(p, ref) && !ref.empty()) {
            return ref;
        }
        return PathToUtf8(p);
    }

} // namespace

    AnimationStudioPanel::AnimationStudioPanel() {
        m_ClipDoc.NewClip("NewClip");
        m_ControllerDoc.NewController("NewController");
        m_RetargetDoc.NewProfile("NewRetargetProfile");
    }

    AnimationStudioPanel::~AnimationStudioPanel() {
        Shutdown();
    }

    const char* AnimationStudioPanel::ModeLabel(AnimationStudioMode mode) noexcept {
        switch (mode) {
            case AnimationStudioMode::Rig:        return "Rig";
            case AnimationStudioMode::Clip:       return "Clip";
            case AnimationStudioMode::Controller: return "Controller";
            case AnimationStudioMode::Retarget:   return "Retarget";
        }
        return "Rig";
    }

    std::optional<AnimationStudioMode> AnimationStudioPanel::ModeForAssetKind(AssetKind kind) noexcept {
        switch (kind) {
            case AssetKind::Skeleton:
            case AssetKind::SkeletalMesh:
                return AnimationStudioMode::Rig;
            case AssetKind::AnimationClip:
                return AnimationStudioMode::Clip;
            case AssetKind::AnimatorController:
                return AnimationStudioMode::Controller;
            case AssetKind::AnimationRetargetProfile:
                return AnimationStudioMode::Retarget;
            default:
                return std::nullopt;
        }
    }

    void AnimationStudioPanel::InitRHI(ImGuiLayer* imguiLayer) {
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
            desc.DebugName = "AnimationStudioPreviewViewport";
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

    void AnimationStudioPanel::SetSceneContext(Scene* scene, const SceneSerializerContext* serializerContext) {
        m_HostScene = scene;
        m_SerializerContext = serializerContext;
    }

    void AnimationStudioPanel::SetSceneRenderSettings(const SceneRenderSettings& settings) {
        m_HostRenderSettings = settings;
        m_HasHostRenderSettings = true;
    }

    void AnimationStudioPanel::ReleaseSourcePreviewResources() {
        m_SourcePreviewActor = {};
        if (m_SourcePreviewScene) {
            m_SourcePreviewScene->Clear();
            m_SourcePreviewScene.reset();
        }
        if (m_SourcePreviewRHIViewport) {
            m_SourcePreviewRHIViewport->Shutdown();
            m_SourcePreviewRHIViewport.reset();
        }
        m_SourceHeadlessPreviewTargets.reset();
        if (m_SourcePreviewFramebuffer) {
            auto release = [fbo = std::move(m_SourcePreviewFramebuffer)] {};
            if (m_DeferredRelease) m_DeferredRelease(std::move(release));
            else release();
        }
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_SourcePreviewSceneDirty = true;
    }

    bool AnimationStudioPanel::IsSourcePreviewAllocated() const noexcept {
        return m_SourcePreviewScene != nullptr ||
               m_SourcePreviewRHIViewport != nullptr ||
               m_SourceHeadlessPreviewTargets != nullptr ||
               m_SourcePreviewFramebuffer != nullptr;
    }

    void AnimationStudioPanel::ShutdownPreviewScene() {
        ReleaseSourcePreviewResources();
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};
        m_PreviewSocketProp = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
        m_PreviewControllerAnimator.reset();
        m_LastValidProgram.reset();
        m_CompiledPreviewClip.reset();
        m_ClipPreviewProgram.reset();
        m_ClipPreviewAnimator.reset();
        m_ClipPreviewSkeleton.reset();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
    }

    void AnimationStudioPanel::Shutdown() {
        ShutdownPreviewScene();
        if (m_PreviewRHIViewport) {
            m_PreviewRHIViewport->Shutdown();
            m_PreviewRHIViewport.reset();
        }
        m_HeadlessPreviewTargets.reset();
        if (m_PreviewFramebuffer) {
            auto release = [fbo = std::move(m_PreviewFramebuffer)] {};
            if (m_DeferredRelease) m_DeferredRelease(std::move(release));
            else release();
        }
        m_ImGuiLayer = nullptr;
        m_DeferredRelease = {};
    }

    void AnimationStudioPanel::TickBackground() {
        ++m_BackgroundTickCount;
        // Never dispatch offscreen 3D GPU preview passes while inactive in another workspace tab.
        // Also release any secondary Source preview targets left from Retarget mode.
        if (IsSourcePreviewAllocated()) {
            ReleaseSourcePreviewResources();
        }
    }

    void AnimationStudioPanel::SetMode(AnimationStudioMode mode) {
        if (m_Mode == mode) return;
        const bool leavingRetarget = (m_Mode == AnimationStudioMode::Retarget && mode != AnimationStudioMode::Retarget);
        m_Mode = mode;
        if (leavingRetarget) {
            ReleaseSourcePreviewResources();
        }
        if (m_Mode == AnimationStudioMode::Controller) {
            RecompileControllerForPreview();
        } else if (m_Mode == AnimationStudioMode::Clip) {
            m_ClipPreviewRev = 0; // force re-sample clip into preview actor
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            m_SourcePreviewSceneDirty = true;
            m_RetargetEvaluatedRev = 0;
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        } else if (m_Mode == AnimationStudioMode::Rig) {
            ResetPreviewPose();
        }
    }

    bool AnimationStudioPanel::PathsReferToSameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
        if (a.empty() || b.empty()) return false;
        std::error_code ec;
        if (std::filesystem::equivalent(a, b, ec) && !ec) return true;
        auto ca = std::filesystem::weakly_canonical(a, ec);
        auto normA = (ec ? a.lexically_normal() : ca).generic_string();
        ec.clear();
        auto cb = std::filesystem::weakly_canonical(b, ec);
        auto normB = (ec ? b.lexically_normal() : cb).generic_string();
        return normA == normB;
    }

    bool AnimationStudioPanel::MatchesRigContext(const std::filesystem::path& skeletonPath,
                                                   const std::string& rigSignature) const {
        if (!m_SkeletonPath.empty() && !skeletonPath.empty() && PathsReferToSameFile(m_SkeletonPath, skeletonPath)) {
            return true;
        }
        if (!m_RigSignature.empty() && !rigSignature.empty() && m_RigSignature == rigSignature) {
            return true;
        }
        return false;
    }

    bool AnimationStudioPanel::HasOpenAssetPath(const std::filesystem::path& path) const {
        if (path.empty()) return false;
        if (PathsReferToSameFile(m_SkeletonPath, path)) return true;
        if (PathsReferToSameFile(m_PreviewMeshPath, path)) return true;
        if (!m_ClipDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_ClipDoc.GetFilePath()), path)) return true;
        if (!m_ControllerDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_ControllerDoc.GetFilePath()), path)) return true;
        if (!m_RetargetDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_RetargetDoc.GetFilePath()), path)) return true;
        return false;
    }

    void AnimationStudioPanel::NewClipDocument(const std::string& name) {
        if (m_ClipDoc.NewClip(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string skelRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                    skelRef = PathToUtf8(m_SkeletonPath);
                }
                m_ClipDoc.SetClipProperties(name.empty() ? "NewClip" : name, 1.0f, 30.0f, skelRef, m_RigSignature);
            }
            m_ClipPreviewRev = 0;
            m_PreviewTimeSeconds = 0.0f;
            m_Mode = AnimationStudioMode::Clip;
            m_PreviewSceneDirty = true;
        }
    }

    void AnimationStudioPanel::NewControllerDocument(const std::string& name) {
        if (m_ControllerDoc.NewController(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string skelRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                    skelRef = PathToUtf8(m_SkeletonPath);
                }
                m_ControllerDoc.SetControllerProperties(name.empty() ? "NewController" : name, skelRef, m_RigSignature);
            }
            m_ControllerCompiledRev = 0;
            m_Mode = AnimationStudioMode::Controller;
            m_PreviewSceneDirty = true;
        }
    }

    void AnimationStudioPanel::NewRetargetDocument(const std::string& name) {
        if (m_RetargetDoc.NewProfile(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string tgtRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, tgtRef)) {
                    tgtRef = PathToUtf8(m_SkeletonPath);
                }
                const std::string rootName = m_SkeletonDef.Bones.empty()
                    ? std::string{}
                    : m_SkeletonDef.Bones.front().Name;
                m_RetargetDoc.Modify("Initialize Target Rig", [&](AnimationRetargetProfileDefinition& def) {
                    def.TargetSkeletonRef = tgtRef;
                    def.TargetRigSignature = m_RigSignature;
                    if (def.TargetRootBoneName.empty()) def.TargetRootBoneName = rootName;
                    return true;
                });
            }
            m_RetargetBakedPreviewClip.reset();
            m_RetargetTargetProgram.reset();
            m_RetargetTargetAnimator.reset();
            m_RetargetEvaluatedRev = 0;
            m_SourcePreviewSceneDirty = true;
            SetMode(AnimationStudioMode::Retarget);
        }
    }

    void AnimationStudioPanel::ResetToUntitled() {
        m_ClipDoc.CancelTransaction();
        m_ClipDragActive = false;
        m_CurveDragActive = false;
        m_SkeletonPath.clear();
        m_SkeletonDef = {};
        m_PreviewMeshDef = {};
        m_Skeleton.reset();
        m_RigSignature.clear();
        m_PreviewMeshPath.clear();
        m_CompatibleMeshPaths.clear();
        m_CompatibleClipPaths.clear();
        m_SelectedBoneName.clear();
        m_HoveredBoneName.clear();
        m_RevealedBoneTrack.clear();
        m_SelectedKeys.clear();
        m_ClipDoc.NewClip("NewClip");
        m_ControllerDoc.NewController("NewController");
        m_RetargetDoc.NewProfile("NewRetargetProfile");
        m_CompiledPreviewClip.reset();
        m_ClipPreviewProgram.reset();
        m_ClipPreviewAnimator.reset();
        m_ClipPreviewSkeleton.reset();
        m_LastValidProgram.reset();
        m_PreviewControllerAnimator.reset();
        m_ControllerErrors.clear();
        m_ControllerErrorNodeIds.clear();
        m_PreviewRecentEvents.clear();
        m_SelectedMaskId.clear();
        m_SelectedLayerId.clear();
        m_SelectedActionId.clear();
        m_PreviewFloatCache.clear();
        m_PreviewIntCache.clear();
        m_PreviewBoolCache.clear();
        m_SourceSkeletonPath.clear();
        m_SourceMeshPath.clear();
        m_SourceClipPath.clear();
        m_LastBakedClipPath.clear();
        m_CompatibleSourceMeshPaths.clear();
        m_CompatibleSourceClipPaths.clear();
        m_SourceSkeletonDef = {};
        m_SourceSkeleton.reset();
        m_SourceClipDef = {};
        m_SourceClipRuntime.reset();
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
        m_RetargetEvaluatedRev = 0;
        m_SourcePreviewTimeSeconds = 0.0f;
        m_SourcePreviewSceneDirty = true;
        m_Mode = AnimationStudioMode::Rig;
        m_PreviewSceneDirty = true;
        m_PreviewCameraReset = true;
    }

    void AnimationStudioPanel::LoadRigFromReference(const std::string& skeletonRef, const std::string& ownerPath) {
        if (skeletonRef.empty()) return;
        const std::filesystem::path resolvedSkelPath = ResolveRefToAbsolute(skeletonRef, ownerPath);
        if (resolvedSkelPath.empty()) return;

        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), def, &err)) {
            m_StatusBanner = err.empty() ? "Failed loading skeleton" : err;
            m_StatusIsError = true;
            return;
        }
        auto skel = BuildAnimationSkeleton(def, &err);
        if (!skel) {
            m_StatusBanner = err.empty() ? "Invalid skeleton resource" : err;
            m_StatusIsError = true;
            return;
        }

        const bool changedRig = (!m_Skeleton) || !PathsReferToSameFile(m_SkeletonPath, resolvedSkelPath);
        m_SkeletonPath = resolvedSkelPath;
        m_SkeletonDef = std::move(def);
        m_Skeleton = std::move(skel);
        m_RigSignature = m_SkeletonDef.CompatibilitySignature;
        if (changedRig) {
            m_PreviewMeshPath.clear();
            m_PreviewMeshDef = {};
            m_SelectedBoneName.clear();
            m_HoveredBoneName.clear();
            m_RevealedBoneTrack.clear();
        }
        DiscoverCompatiblePreviewMeshes();
        DiscoverCompatibleClipPaths();
        if (m_PreviewMeshPath.empty() && !m_CompatibleMeshPaths.empty()) {
            m_PreviewMeshPath = m_CompatibleMeshPaths.front();
        }
        if (!m_PreviewMeshPath.empty()) {
            SkeletalMeshDefinition meshDef;
            if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(m_PreviewMeshPath), meshDef)) {
                m_PreviewMeshDef = std::move(meshDef);
            }
        }
        if (changedRig || !m_PreviewScene) {
            m_PreviewSceneDirty = true;
        }
        if (changedRig) {
            m_PreviewCameraReset = true;
        }
    }

    namespace {
        void ScanCompatibleAnimationAssets(const std::filesystem::path& skelPath,
                                           const std::string& rigSig,
                                           AssetKind kind,
                                           std::vector<std::filesystem::path>& outPaths) {
            outPaths.clear();
            const std::filesystem::path assetRoot = FileSystem::GetAssetDirectory();
            std::vector<std::filesystem::path> scanRoots;
            if (!assetRoot.empty()) scanRoots.push_back(assetRoot);
            if (!skelPath.empty()) {
                const auto skelDir = skelPath.parent_path();
                if (!skelDir.empty() && skelDir != assetRoot) scanRoots.push_back(skelDir);
            }

            std::error_code ec;
            for (const auto& root : scanRoots) {
                if (!std::filesystem::exists(root, ec)) continue;
                for (const auto& entry : std::filesystem::recursive_directory_iterator(
                         root, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (ec || !entry.is_regular_file(ec)) continue;
                    if (entry.path().extension() != ".axleasset") continue;
                    if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path())) != kind) continue;

                    std::filesystem::path refSkelPath;
                    std::string sig;
                    if (kind == AssetKind::AnimationClip) {
                        AnimationClipDefinition clipDef;
                        if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(entry.path()), clipDef)) continue;
                        refSkelPath = ResolveRefToAbsolute(clipDef.SkeletonRef, PathToUtf8(entry.path()));
                        sig = clipDef.CompatibilitySignature;
                    } else if (kind == AssetKind::SkeletalMesh) {
                        SkeletalMeshDefinition meshDef;
                        if (!AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(entry.path()), meshDef)) continue;
                        refSkelPath = ResolveRefToAbsolute(meshDef.SkeletonRef, PathToUtf8(entry.path()));
                    } else {
                        continue;
                    }

                    const bool sigMatches = (kind == AssetKind::AnimationClip && !rigSig.empty() && !sig.empty() && sig == rigSig);
                    const bool pathMatches = (!skelPath.empty() && !refSkelPath.empty() &&
                                              std::filesystem::weakly_canonical(refSkelPath, ec) == std::filesystem::weakly_canonical(skelPath, ec));
                    if (sigMatches || pathMatches) {
                        const bool dup = std::any_of(outPaths.begin(), outPaths.end(), [&](const auto& existing) {
                            std::error_code de;
                            return std::filesystem::weakly_canonical(existing, de) == std::filesystem::weakly_canonical(entry.path(), de);
                        });
                        if (!dup) outPaths.push_back(entry.path());
                    }
                }
            }
            std::sort(outPaths.begin(), outPaths.end());
        }
    }

    void AnimationStudioPanel::DiscoverCompatibleClipPaths() {
        ScanCompatibleAnimationAssets(m_SkeletonPath, m_RigSignature, AssetKind::AnimationClip, m_CompatibleClipPaths);
    }

    void AnimationStudioPanel::DiscoverCompatiblePreviewMeshes() {
        ScanCompatibleAnimationAssets(m_SkeletonPath, m_RigSignature, AssetKind::SkeletalMesh, m_CompatibleMeshPaths);
    }

    void AnimationStudioPanel::DiscoverCompatibleSourceAssets() {
        ScanCompatibleAnimationAssets(
            m_SourceSkeletonPath, m_SourceSkeletonDef.CompatibilitySignature, AssetKind::SkeletalMesh, m_CompatibleSourceMeshPaths);
        ScanCompatibleAnimationAssets(
            m_SourceSkeletonPath, m_SourceSkeletonDef.CompatibilitySignature, AssetKind::AnimationClip, m_CompatibleSourceClipPaths);
    }

    void AnimationStudioPanel::LoadSourceRigFromReference(const std::string& skeletonRef, const std::string& ownerPath) {
        if (skeletonRef.empty()) return;
        const std::filesystem::path resolvedSkelPath = ResolveRefToAbsolute(skeletonRef, ownerPath);
        if (resolvedSkelPath.empty()) return;

        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), def, &err)) {
            m_StatusBanner = err.empty() ? "Failed loading source skeleton" : err;
            m_StatusIsError = true;
            return;
        }
        auto skel = BuildAnimationSkeleton(def, &err);
        if (!skel) {
            m_StatusBanner = err.empty() ? "Invalid source skeleton resource" : err;
            m_StatusIsError = true;
            return;
        }

        const bool changedRig = (!m_SourceSkeleton) || !PathsReferToSameFile(m_SourceSkeletonPath, resolvedSkelPath);
        m_SourceSkeletonPath = resolvedSkelPath;
        m_SourceSkeletonDef = std::move(def);
        m_SourceSkeleton = std::move(skel);
        if (changedRig) {
            m_SourceMeshPath.clear();
            m_SourceClipPath.clear();
            m_SourceClipDef = {};
            m_SourceClipRuntime.reset();
            m_SourcePreviewProgram.reset();
            m_SourcePreviewAnimator.reset();
        }
        DiscoverCompatibleSourceAssets();
        if (m_SourceMeshPath.empty() && !m_CompatibleSourceMeshPaths.empty()) {
            m_SourceMeshPath = m_CompatibleSourceMeshPaths.front();
        }
        if (m_SourceClipPath.empty() && !m_CompatibleSourceClipPaths.empty()) {
            std::string clipErr;
            SetRetargetSourceClip(m_CompatibleSourceClipPaths.front(), &clipErr);
        }
        if (changedRig || !m_SourcePreviewScene) {
            m_SourcePreviewSceneDirty = true;
        }
    }

    bool AnimationStudioPanel::OpenAsset(const std::filesystem::path& path, std::string* outError) {
        if (outError) outError->clear();
        m_StatusBanner.clear();
        m_StatusIsError = false;

        const std::filesystem::path resolved = path.is_absolute() ? path : FileSystem::ResolveAssetPath(path);
        const std::string resolvedStr = PathToUtf8(resolved);
        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(resolvedStr);
        const auto targetMode = ModeForAssetKind(kind);
        if (!targetMode.has_value()) {
            const std::string err = "Asset is not a recognized animation asset: " + resolvedStr;
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }

        switch (kind) {
            case AssetKind::Skeleton: {
                SkeletonDefinition def;
                std::string err;
                if (!AnimationAssetCodec::LoadSkeleton(resolvedStr, def, &err)) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                auto skel = BuildAnimationSkeleton(def, &err);
                if (!skel) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_SkeletonPath = resolved;
                m_SkeletonDef = std::move(def);
                m_Skeleton = std::move(skel);
                m_RigSignature = m_SkeletonDef.CompatibilitySignature;
                DiscoverCompatiblePreviewMeshes();
                DiscoverCompatibleClipPaths();
                m_PreviewMeshDef = {};
                if (!m_CompatibleMeshPaths.empty()) {
                    m_PreviewMeshPath = m_CompatibleMeshPaths.front();
                    SkeletalMeshDefinition meshDef;
                    if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(m_PreviewMeshPath), meshDef)) {
                        m_PreviewMeshDef = std::move(meshDef);
                    }
                } else {
                    m_PreviewMeshPath.clear();
                }
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
                RebuildPreviewScene();
                m_StatusBanner = "Opened Skeleton: " + m_SkeletonDef.Name;
                return true;
            }
            case AssetKind::SkeletalMesh: {
                SkeletalMeshDefinition meshDef;
                std::string err;
                if (!AnimationAssetCodec::LoadSkeletalMesh(resolvedStr, meshDef, &err)) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                LoadRigFromReference(meshDef.SkeletonRef, resolvedStr);
                m_PreviewMeshPath = resolved;
                m_PreviewMeshDef = meshDef;
                const bool alreadyListed = std::any_of(m_CompatibleMeshPaths.begin(), m_CompatibleMeshPaths.end(), [&](const auto& p) {
                    return PathsReferToSameFile(p, resolved);
                });
                if (!alreadyListed) m_CompatibleMeshPaths.push_back(resolved);
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
                RebuildPreviewScene();
                m_StatusBanner = "Opened Skeletal Mesh: " + meshDef.Name;
                return true;
            }
            case AssetKind::AnimationClip: {
                std::string err;
                AnimationEditorDocument candidate;
                if (candidate.OpenClip(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_ClipDoc = std::move(candidate);
                m_SelectedKeys.clear();
                m_RevealedBoneTrack.clear();
                m_ActiveCurveName = m_ClipDoc.GetDefinition().Curves.empty() ? std::string{} : m_ClipDoc.GetDefinition().Curves.front().Name;
                m_SelectedCurveKeyIndex = -1;
                LoadRigFromReference(m_ClipDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ClipPreviewRev = 0;
                m_PreviewTimeSeconds = 0.0f;
                SetMode(AnimationStudioMode::Clip);
                if (m_PreviewSceneDirty || !m_PreviewScene) {
                    RebuildPreviewScene();
                }
                UpdateClipPreviewPose(0.0f);
                m_StatusBanner = "Opened Animation Clip: " + m_ClipDoc.GetDefinition().Name;
                return true;
            }
            case AssetKind::AnimatorController: {
                std::string err;
                AnimatorEditorDocument candidate;
                if (candidate.OpenController(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_ControllerDoc = std::move(candidate);
                m_ControllerErrors.clear();
                m_ControllerErrorNodeIds.clear();
                m_PreviewRecentEvents.clear();
                m_PreviewFloatCache.clear();
                m_PreviewIntCache.clear();
                m_PreviewBoolCache.clear();
                m_SelectedMaskId = m_ControllerDoc.GetDefinition().Masks.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Masks.front().Id;
                m_SelectedLayerId = m_ControllerDoc.GetDefinition().Layers.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Layers.front().Id;
                m_SelectedActionId = m_ControllerDoc.GetDefinition().Actions.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Actions.front().Id;
                LoadRigFromReference(m_ControllerDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ControllerCompiledRev = 0;
                SetMode(AnimationStudioMode::Controller);
                if (m_PreviewSceneDirty || !m_PreviewScene) {
                    RebuildPreviewScene();
                }
                RecompileControllerForPreview();
                m_ControllerCanvas.FrameAll(BuildControllerCanvasModel(), 60.0f);
                m_StatusBanner = "Opened Animator Controller: " + m_ControllerDoc.GetDefinition().Name;
                return true;
            }
            case AssetKind::AnimationRetargetProfile: {
                std::string err;
                RetargetEditorDocument candidate;
                if (candidate.OpenProfile(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_RetargetDoc = std::move(candidate);
                m_RetargetBakedPreviewClip.reset();
                m_RetargetTargetProgram.reset();
                m_RetargetTargetAnimator.reset();
                m_RetargetEvaluatedRev = 0;
                const auto& def = m_RetargetDoc.GetDefinition();
                LoadRigFromReference(def.TargetSkeletonRef, resolvedStr);
                if (!def.SourceSkeletonRef.empty()) {
                    LoadSourceRigFromReference(def.SourceSkeletonRef, resolvedStr);
                }
                if (m_BakeOutputPathBuf[0] == '\0' && !resolved.empty()) {
                    const std::filesystem::path defaultOut = resolved.parent_path() / (def.Name + "_BakedClip.axleasset");
                    std::snprintf(m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf), "%s", PathToUtf8(defaultOut).c_str());
                }
                SetMode(AnimationStudioMode::Retarget);
                m_PreviewSceneDirty = true;
                m_SourcePreviewSceneDirty = true;
                EvaluateRetargetPreview();
                m_StatusBanner = "Opened Retarget Profile: " + m_RetargetDoc.GetDefinition().Name;
                return true;
            }
            default:
                return false;
        }
    }

    void AnimationStudioPanel::SetPreviewMeshPath(const std::filesystem::path& meshPath) {
        m_PreviewMeshPath = meshPath;
        m_PreviewMeshDef = {};
        if (!meshPath.empty()) {
            SkeletalMeshDefinition meshDef;
            if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(meshPath), meshDef)) {
                m_PreviewMeshDef = std::move(meshDef);
            }
        }
        m_PreviewCameraReset = true;
        m_PreviewSceneDirty = true;
        RebuildPreviewScene();
    }

    std::string AnimationStudioPanel::GetWorkspaceTitle() const {
        if (!m_SkeletonDef.Name.empty()) {
            return m_SkeletonDef.Name;
        }
        if (const auto p = GetActiveDocumentPath(); p.has_value() && !p->empty()) {
            return PathToUtf8(p->stem());
        }
        return "Animation Studio";
    }

    std::optional<std::filesystem::path> AnimationStudioPanel::GetActiveDocumentPath() const {
        switch (m_Mode) {
            case AnimationStudioMode::Rig:
                if (!m_PreviewMeshPath.empty()) return m_PreviewMeshPath;
                if (!m_SkeletonPath.empty()) return m_SkeletonPath;
                return std::nullopt;
            case AnimationStudioMode::Clip:
                return m_ClipDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_ClipDoc.GetFilePath()));
            case AnimationStudioMode::Controller:
                return m_ControllerDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_ControllerDoc.GetFilePath()));
            case AnimationStudioMode::Retarget:
                return m_RetargetDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_RetargetDoc.GetFilePath()));
        }
        return std::nullopt;
    }

    void AnimationStudioPanel::NotifyPublished(const std::filesystem::path& path) {
        if (m_OnPublished && !path.empty()) {
            m_OnPublished(path);
        }
    }

    bool AnimationStudioPanel::SaveClipDocument(std::string* outError) {
        std::string err;
        if (!m_ClipDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_ClipDoc.GetFilePath()));
        m_StatusBanner = "Saved Clip: " + m_ClipDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveClipDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_ClipDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Clip As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardClipChanges(std::string* outError) {
        if (m_ClipDoc.IsInTransaction()) {
            CancelKeyDrag();
            CancelCurveKeyDrag();
        }
        if (m_ClipDoc.GetFilePath().empty()) {
            std::string skelRef;
            if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            m_ClipDoc = AnimationEditorDocument{};
            m_ClipDoc.NewClip("NewClip");
            if (!skelRef.empty()) m_ClipDoc.SetClipProperties("NewClip", 1.0f, 30.0f, skelRef, m_RigSignature);
            m_SelectedKeys.clear();
            m_SelectedCurveKeyIndex = -1;
            m_ClipPreviewRev = 0;
            if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            return true;
        }
        if (m_ClipDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            const bool ok = (m_ClipDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed);
            if (ok) {
                RepairClipKeySelection();
                m_SelectedCurveKeyIndex = -1;
                m_ClipPreviewRev = 0;
                if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else {
                m_ClipDoc.CancelPendingAction();
            }
            return ok;
        }
        return !m_ClipDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveControllerDocument(std::string* outError) {
        std::string err;
        if (!m_ControllerDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_ControllerDoc.GetFilePath()));
        m_StatusBanner = "Saved Controller: " + m_ControllerDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveControllerDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_ControllerDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Controller As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardControllerChanges(std::string* outError) {
        if (m_ControllerDoc.GetFilePath().empty()) {
            std::string skelRef;
            if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            m_ControllerDoc = AnimatorEditorDocument{};
            m_ControllerDoc.NewController("NewController");
            if (!skelRef.empty()) m_ControllerDoc.SetControllerProperties("NewController", skelRef, m_RigSignature);
            m_ControllerCompiledRev = 0;
            return true;
        }
        if (m_ControllerDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            const bool ok = (m_ControllerDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed);
            if (ok) {
                RefreshControllerAfterUndoRedo();
            } else {
                m_ControllerDoc.CancelPendingAction();
            }
            return ok;
        }
        return !m_ControllerDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveRetargetDocument(std::string* outError) {
        std::string err;
        if (!m_RetargetDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_RetargetDoc.GetFilePath()));
        m_StatusBanner = "Saved Retarget Profile: " + m_RetargetDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveRetargetDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_RetargetDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Retarget Profile As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardRetargetChanges(std::string* outError) {
        if (m_RetargetDoc.GetFilePath().empty()) {
            m_RetargetDoc = RetargetEditorDocument{};
            m_RetargetDoc.NewProfile("NewRetargetProfile");
            return true;
        }
        if (m_RetargetDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            return m_RetargetDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed;
        }
        return !m_RetargetDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveActiveDocument(std::string* outError) {
        switch (m_Mode) {
            case AnimationStudioMode::Clip:       return SaveClipDocument(outError);
            case AnimationStudioMode::Controller: return SaveControllerDocument(outError);
            case AnimationStudioMode::Retarget:   return SaveRetargetDocument(outError);
            case AnimationStudioMode::Rig:
            default:
                return SaveAllDocuments(outError);
        }
    }

    bool AnimationStudioPanel::SaveAllDocuments(std::string* outError) {
        if (IsClipDirty() && !SaveClipDocument(outError)) return false;
        if (IsControllerDirty() && !SaveControllerDocument(outError)) return false;
        if (IsRetargetDirty() && !SaveRetargetDocument(outError)) return false;
        return true;
    }

    bool AnimationStudioPanel::DiscardAllChanges(std::string* outError) {
        if (IsClipDirty() && !DiscardClipChanges(outError)) return false;
        if (IsControllerDirty() && !DiscardControllerChanges(outError)) return false;
        if (IsRetargetDirty() && !DiscardRetargetChanges(outError)) return false;
        return true;
    }

    void AnimationStudioPanel::RelocateCleanDocuments(const std::filesystem::path& oldAssets,
                                                     const std::filesystem::path& newAssets) {
        if (oldAssets == newAssets) return;
        const auto rebase = [&](const std::filesystem::path& path) {
            if (path.empty()) return path;
            std::error_code ec;
            const auto rel = std::filesystem::weakly_canonical(path, ec).lexically_relative(std::filesystem::weakly_canonical(oldAssets, ec));
            return (rel.empty() || rel.is_absolute() || *rel.begin() == "..") ? path : (newAssets / rel);
        };
        m_SkeletonPath = rebase(m_SkeletonPath);
        m_PreviewMeshPath = rebase(m_PreviewMeshPath);
        for (auto& p : m_CompatibleMeshPaths) p = rebase(p);
    }

    void AnimationStudioPanel::SetPlaybackSpeed(float speed) {
        m_PlaybackSpeed = std::clamp(speed, 0.0f, 8.0f);
    }

    void AnimationStudioPanel::SetPreviewTimeSeconds(float timeSeconds) {
        auto wrapOrClamp = [&](float t, float duration) {
            const float d = std::max(0.001f, duration);
            if (m_Looping) {
                float wrapped = std::fmod(t, d);
                if (wrapped < 0.0f) wrapped += d;
                return wrapped;
            }
            return std::clamp(t, 0.0f, d);
        };

        if (m_Mode == AnimationStudioMode::Retarget) {
            const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
            const float tgtDur = baked ? baked->Duration : m_SourceClipDef.Duration;
            m_PreviewTimeSeconds = wrapOrClamp(timeSeconds, tgtDur);
            if (m_RetargetSyncPlayback) {
                const float srcDur = m_SourceClipRuntime ? m_SourceClipDef.Duration : tgtDur;
                m_SourcePreviewTimeSeconds = wrapOrClamp(timeSeconds, srcDur);
            }
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
            return;
        }

        const float duration = std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        m_PreviewTimeSeconds = wrapOrClamp(timeSeconds, duration);
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::SetSourcePreviewTimeSeconds(float timeSeconds) {
        const float srcDur = std::max(0.001f, m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f);
        if (m_Looping) {
            float wrapped = std::fmod(timeSeconds, srcDur);
            if (wrapped < 0.0f) wrapped += srcDur;
            m_SourcePreviewTimeSeconds = wrapped;
        } else {
            m_SourcePreviewTimeSeconds = std::clamp(timeSeconds, 0.0f, srcDur);
        }
        if (m_Mode == AnimationStudioMode::Retarget && m_RetargetSyncPlayback) {
            const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
            const float tgtDur = std::max(0.001f, baked ? baked->Duration : srcDur);
            if (m_Looping) {
                float wrapped = std::fmod(timeSeconds, tgtDur);
                if (wrapped < 0.0f) wrapped += tgtDur;
                m_PreviewTimeSeconds = wrapped;
            } else {
                m_PreviewTimeSeconds = std::clamp(timeSeconds, 0.0f, tgtDur);
            }
        }
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::StepFrame(int deltaFrames) {
        const float fps = (m_Mode == AnimationStudioMode::Retarget)
            ? (m_SourceClipDef.FrameRate > 0.0f ? m_SourceClipDef.FrameRate
               : (m_RetargetDoc.GetDefinition().SampleRate > 0 ? static_cast<float>(m_RetargetDoc.GetDefinition().SampleRate) : 30.0f))
            : (m_ClipDoc.GetDefinition().FrameRate > 0.0f ? m_ClipDoc.GetDefinition().FrameRate : 30.0f);
        const float dt = static_cast<float>(deltaFrames) / fps;
        if (m_Mode == AnimationStudioMode::Controller) {
            m_Playing = false;
            StepControllerPreview(std::max(0.0f, dt));
        } else {
            m_Playing = false;
            SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt);
        }
    }

    void AnimationStudioPanel::ResetPreviewPose() {
        m_PreviewTimeSeconds = 0.0f;
        m_SourcePreviewTimeSeconds = 0.0f;
        m_Playing = false;
        m_PreviewRecentEvents.clear();
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                if (m_Mode == AnimationStudioMode::Controller) {
                    for (const auto& [n, v] : m_PreviewFloatCache) ac.AnimatorInstance->SetFloat(n, v);
                    for (const auto& [n, v] : m_PreviewIntCache) ac.AnimatorInstance->SetInt(n, v);
                    for (const auto& [n, v] : m_PreviewBoolCache) ac.AnimatorInstance->SetBool(n, v);
                }
                ac.AnimatorInstance->Update(0.0f);
                if (ac.AnimatorInstance->GetStateMachine()) {
                    ac.AnimatorInstance->GetStateMachine()->ClearCommittedEvents();
                }
            }
            ac.HasPresentationHistory = false;
        }
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(0.0f);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(0.0f, 0.0f);
        } else {
            SyncPreviewSocketProp();
        }
    }

    void AnimationStudioPanel::ResetPreviewCamera() {
        m_CameraYaw = 35.0f;
        m_CameraPitch = 18.0f;
        m_CameraZoom = 1.0f;
        m_CameraPanOffset = glm::vec3(0.0f);
        m_PreviewCameraReset = true;
    }

    namespace {
        /// Computes posed local bounds for preview framing, preferring deformed joint bounds
        /// over raw unskinned vertex bounds (whose units may be pre-skeleton scale, e.g. cm).
        bool ComputePreviewFocusBounds(const std::shared_ptr<const SkeletalMesh>& mesh,
                                       const std::shared_ptr<const Skeleton>& fallbackSkeleton,
                                       const std::vector<glm::mat4>& globals,
                                       glm::vec3& outMin,
                                       glm::vec3& outMax) {
            const std::shared_ptr<const Skeleton> skel = (mesh && mesh->GetSkeleton())
                ? mesh->GetSkeleton()
                : fallbackSkeleton;
            std::vector<glm::mat4> activeGlobals = globals;
            if (skel && activeGlobals.size() < skel->GetBoneCount()) {
                skel->ComputeBindPoseGlobalTransforms(activeGlobals);
            }
            if (mesh && skel && !mesh->GetJointBounds().empty() && !activeGlobals.empty()) {
                if (AnimationPose::ComputeDeformedBounds(*skel, mesh->GetJointBounds(), activeGlobals, outMin, outMax)) {
                    return true;
                }
            }
            if (skel && !activeGlobals.empty()) {
                bool hasJoint = false;
                glm::vec3 jMin(0.0f), jMax(0.0f);
                for (const glm::mat4& m : activeGlobals) {
                    const glm::vec3 p(m[3]);
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
                        continue;
                    }
                    if (!hasJoint) {
                        jMin = p;
                        jMax = p;
                        hasJoint = true;
                    } else {
                        jMin = glm::min(jMin, p);
                        jMax = glm::max(jMax, p);
                    }
                }
                if (hasJoint && glm::length(jMax - jMin) > 1e-4f) {
                    outMin = jMin;
                    outMax = jMax;
                    return true;
                }
            }
            if (mesh) {
                outMin = mesh->GetBoundsMin();
                outMax = mesh->GetBoundsMax();
                return true;
            }
            return false;
        }
    } // namespace

    void AnimationStudioPanel::FocusPreviewBounds() {
        std::shared_ptr<const SkeletalMesh> previewMesh;
        if (m_PreviewActor && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
            previewMesh = m_PreviewActor.GetComponent<SkeletalMeshComponent>().Mesh;
        }
        glm::vec3 bMin(0.0f), bMax(0.0f);
        if (ComputePreviewFocusBounds(previewMesh, m_Skeleton, GetCurrentPreviewGlobalMatrices(), bMin, bMax)) {
            m_PreviewFocusCenter = 0.5f * (bMin + bMax);
            m_PreviewFocusRadius = std::max(0.5f, glm::length(bMax - bMin) * 0.5f);
            m_CameraPanOffset = glm::vec3(0.0f);
            m_CameraZoom = 1.0f;
            return;
        }
        m_PreviewFocusCenter = glm::vec3(0.0f, 0.9f, 0.0f);
        m_PreviewFocusRadius = 1.6f;
        m_CameraPanOffset = glm::vec3(0.0f);
        m_CameraZoom = 1.0f;
    }

    void AnimationStudioPanel::SetPreviewSize(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(32u, width);
        m_PreviewHeight = std::max(32u, height);
    }

    void AnimationStudioPanel::SetSourcePreviewSize(uint32_t width, uint32_t height) {
        m_SourcePreviewWidth = std::max(32u, width);
        m_SourcePreviewHeight = std::max(32u, height);
    }

    void AnimationStudioPanel::SyncPreviewLighting(Scene& targetScene) {
        Entity fill = targetScene.CreateEntity("StudioFillLight");
        auto& dlc2 = fill.AddComponent<DirectionalLightComponent>();
        dlc2.Azimuth = 225.0f;
        dlc2.Elevation = 30.0f;
        dlc2.Color = glm::vec3(0.85f, 0.90f, 1.0f);
        dlc2.Intensity = 0.5f;
        dlc2.AmbientIntensity = 0.05f;
        dlc2.CastShadows = false;

        Entity key = targetScene.CreateEntity("StudioKeyLight");
        auto& dlc1 = key.AddComponent<DirectionalLightComponent>();
        dlc1.Azimuth = 45.0f;
        dlc1.Elevation = 50.0f;
        dlc1.Color = glm::vec3(1.0f);
        dlc1.Intensity = 1.4f;
        dlc1.AmbientIntensity = 0.35f;
        dlc1.CastShadows = false;

        if (&targetScene == m_PreviewScene.get()) {
            m_PreviewFillLight = fill;
            m_PreviewKeyLight = key;
        }
    }

    void AnimationStudioPanel::RebuildSourcePreviewScene() {
        m_SourcePreviewActor = {};
        m_SourcePreviewScene = std::make_shared<Scene>();
        SyncPreviewLighting(*m_SourcePreviewScene);

        if (m_ShowPedestal) {
            Entity pedestal = m_SourcePreviewScene->CreateEntity("StudioSourcePedestal");
            auto& tc = pedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(5.0f, 1.0f, 5.0f);
            auto& mc = pedestal.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://plane";
            mc.PatternMode = 1;
            mc.TileScale = 4.0f;
            mc.Color1 = glm::vec4(0.14f, 0.16f, 0.20f, 1.0f);
            mc.Color2 = glm::vec4(0.09f, 0.11f, 0.14f, 1.0f);
        }

        m_SourcePreviewActor = m_SourcePreviewScene->CreateEntity("SourceRetargetCharacter");
        auto& skm = m_SourcePreviewActor.AddComponent<SkeletalMeshComponent>();
        if (!m_SourceMeshPath.empty()) {
            std::string ref;
            if (!FileSystem::MakeAssetReference(m_SourceMeshPath, ref)) {
                ref = PathToUtf8(m_SourceMeshPath);
            }
            skm.AssetPath = ref;
        }
        if (!m_SourceSkeletonPath.empty()) {
            std::string skelRef;
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SourceSkeletonPath);
            }
            skm.SkeletonPath = skelRef;
        }

        auto& ac = m_SourcePreviewActor.AddComponent<AnimatorComponent>();
        ac.Playing = false;
        ac.ApplyRootMotion = false;
        ac.AllowSceneEventDispatch = false;

        ResolveAnimationBinding(
            &skm, &ac,
            !m_SourceMeshPath.empty() ? PathToUtf8(m_SourceMeshPath) : PathToUtf8(m_SourceSkeletonPath));

        m_SourcePreviewScene->UpdateWorldTransforms();

        m_SourceFocusCenter = glm::vec3(0.0f, 0.9f, 0.0f);
        m_SourceFocusRadius = 1.6f;
        glm::vec3 bMin(0.0f), bMax(0.0f);
        if (ComputePreviewFocusBounds(skm.Mesh, m_SourceSkeleton, GetCurrentSourcePreviewGlobalMatrices(), bMin, bMax)) {
            m_SourceFocusCenter = 0.5f * (bMin + bMax);
            m_SourceFocusRadius = std::max(0.5f, glm::length(bMax - bMin) * 0.5f);
        }
        m_SourcePreviewSceneDirty = false;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetCurrentSourcePreviewGlobalMatrices() const {
        std::vector<glm::mat4> globals;
        std::shared_ptr<const Skeleton> skel = m_SourceSkeleton;
        if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                if (!skel) skel = ac.AnimatorInstance->GetSkeleton();
                globals = ac.AnimatorInstance->GetGlobalMatrices();
            }
        }
        if (skel && globals.size() != skel->GetBoneCount()) {
            skel->ComputeBindPoseGlobalTransforms(globals);
        }
        return globals;
    }

    bool AnimationStudioPanel::GetSourcePreviewPose(AnimationPose& outPose) const {
        if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                outPose = ac.AnimatorInstance->GetCurrentPose();
                return true;
            }
        }
        return false;
    }

    void AnimationStudioPanel::RebuildPreviewScene() {
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};
        m_PreviewSocketProp = {};

        m_PreviewScene = std::make_shared<Scene>();
        SyncPreviewLighting(*m_PreviewScene);

        if (m_ShowPedestal) {
            m_PreviewPedestal = m_PreviewScene->CreateEntity("StudioPedestal");
            auto& tc = m_PreviewPedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(5.0f, 1.0f, 5.0f);
            auto& mc = m_PreviewPedestal.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://plane";
            mc.PatternMode = 1;
            mc.TileScale = 4.0f;
            mc.Color1 = glm::vec4(0.14f, 0.16f, 0.20f, 1.0f);
            mc.Color2 = glm::vec4(0.09f, 0.11f, 0.14f, 1.0f);
        }

        m_PreviewActor = m_PreviewScene->CreateEntity("StudioCharacter");
        auto& skm = m_PreviewActor.AddComponent<SkeletalMeshComponent>();
        if (!m_PreviewMeshPath.empty()) {
            std::string ref;
            if (!FileSystem::MakeAssetReference(m_PreviewMeshPath, ref)) {
                ref = PathToUtf8(m_PreviewMeshPath);
            }
            skm.AssetPath = ref;
        }
        if (!m_SkeletonPath.empty()) {
            std::string skelRef;
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            skm.SkeletonPath = skelRef;
        }

        auto& ac = m_PreviewActor.AddComponent<AnimatorComponent>();
        ac.Playing = false;
        ac.ApplyRootMotion = false;          // Studio transport never drives root motion into Edit/Play scenes.
        ac.AllowSceneEventDispatch = false;  // Studio transport never dispatches SceneEventBus gameplay events.

        ResolveAnimationBinding(&skm, &ac, !m_PreviewMeshPath.empty() ? PathToUtf8(m_PreviewMeshPath) : PathToUtf8(m_SkeletonPath));

        m_PreviewScene->UpdateWorldTransforms();
        SyncPreviewSocketProp();
        if (m_PreviewCameraReset) {
            FocusPreviewBounds();
            m_PreviewCameraReset = false;
        }
        m_PreviewSceneDirty = false;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetCurrentPreviewGlobalMatrices() const {
        std::vector<glm::mat4> globals;
        std::shared_ptr<const Skeleton> skel = m_Skeleton;
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                if (!skel) skel = ac.AnimatorInstance->GetSkeleton();
                globals = ac.AnimatorInstance->GetGlobalMatrices();
            }
        }
        if (skel && globals.size() != skel->GetBoneCount()) {
            skel->ComputeBindPoseGlobalTransforms(globals);
        }
        return globals;
    }

    void AnimationStudioPanel::SyncPreviewSocketProp() {
        if (!m_PreviewScene) return;
        glm::mat4 socketWorld(1.0f);
        if (!m_TestSocketEnabled || !GetPreviewSocketWorldTransform(socketWorld)) {
            if (m_PreviewSocketProp) {
                m_PreviewScene->DestroyEntity(m_PreviewSocketProp);
                m_PreviewSocketProp = {};
            }
            return;
        }

        if (!m_PreviewSocketProp) {
            m_PreviewSocketProp = m_PreviewScene->CreateEntity("StudioSocketProp");
            auto& mc = m_PreviewSocketProp.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://cube";
            mc.PatternMode = 0;
            mc.Color1 = glm::vec4(0.95f, 0.72f, 0.20f, 1.0f);
        }

        auto& tc = m_PreviewSocketProp.GetComponent<TransformComponent>();
        tc.Translation = glm::vec3(socketWorld[3]);
        const float sx = glm::length(glm::vec3(socketWorld[0]));
        const float sy = glm::length(glm::vec3(socketWorld[1]));
        const float sz = glm::length(glm::vec3(socketWorld[2]));
        tc.Scale = glm::vec3(sx > 1e-6f ? sx : 1e-6f, sy > 1e-6f ? sy : 1e-6f, sz > 1e-6f ? sz : 1e-6f);
        glm::mat3 rotMat(
            glm::vec3(socketWorld[0]) / tc.Scale.x,
            glm::vec3(socketWorld[1]) / tc.Scale.y,
            glm::vec3(socketWorld[2]) / tc.Scale.z);
        const glm::quat q = glm::normalize(glm::quat_cast(rotMat));
        tc.Rotation = glm::degrees(glm::eulerAngles(q));
        m_PreviewScene->UpdateWorldTransforms();
    }

    void AnimationStudioPanel::UpdateClipPreviewPose(float timeSeconds) {
        if (!m_Skeleton || !m_PreviewScene || !m_PreviewActor) return;
        const AnimationClipDefinition* candidate = m_ClipDoc.IsInTransaction()
            ? m_ClipDoc.GetTransactionCandidate()
            : nullptr;
        const AnimationClipDefinition& def = candidate ? *candidate : m_ClipDoc.GetDefinition();
        const bool inTx = (candidate != nullptr);

        const bool needRecompile = !m_CompiledPreviewClip || !m_ClipPreviewProgram || !m_ClipPreviewAnimator ||
                                   m_ClipPreviewSkeleton != m_Skeleton ||
                                   m_ClipPreviewLooping != m_Looping ||
                                   inTx || m_ClipPreviewWasInTransaction ||
                                   m_ClipPreviewRev != m_ClipDoc.GetCurrentRevision();
        if (needRecompile) {
            m_CompiledPreviewClip = BuildRuntimeClipFromDef(def, m_Skeleton);
            m_ClipPreviewRev = m_ClipDoc.GetCurrentRevision();
            m_ClipPreviewSkeleton = m_Skeleton;
            m_ClipPreviewLooping = m_Looping;
            m_ClipPreviewWasInTransaction = inTx;

            BuildSingleClipPreviewProgramAndAnimator(
                def, m_Skeleton, m_SkeletonDef, m_SkeletonPath, m_CompiledPreviewClip, m_Looping,
                m_ClipPreviewProgram, m_ClipPreviewAnimator);
            if (!m_ClipPreviewAnimator) return;
        }

        if (!m_ClipPreviewAnimator) return;
        m_ClipPreviewAnimator->Reset();
        m_ClipPreviewAnimator->Update(std::max(0.0f, timeSeconds));

        auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
        ac.AllowSceneEventDispatch = false;
        ac.ApplyRootMotion = false;
        ac.HasPresentationHistory = false;
        ac.AnimatorInstance = m_ClipPreviewAnimator;
        SyncPreviewSocketProp();
    }

    void AnimationStudioPanel::UpdateRetargetPreviewPoses(float targetTimeSeconds, float sourceTimeSeconds) {
        if (m_SourceSkeleton) {
            if (!m_SourcePreviewScene || m_SourcePreviewSceneDirty) {
                RebuildSourcePreviewScene();
            }
            if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
                if (m_SourceClipRuntime) {
                    if (!m_SourcePreviewAnimator || m_SourcePreviewAnimator->GetSkeleton() != m_SourceSkeleton) {
                        BuildSingleClipPreviewProgramAndAnimator(
                            m_SourceClipDef, m_SourceSkeleton, m_SourceSkeletonDef, m_SourceSkeletonPath,
                            m_SourceClipRuntime, m_Looping, m_SourcePreviewProgram, m_SourcePreviewAnimator);
                    }
                    if (m_SourcePreviewAnimator) {
                        m_SourcePreviewAnimator->Reset();
                        m_SourcePreviewAnimator->Update(std::max(0.0f, sourceTimeSeconds));
                    }
                }
                auto& srcAc = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
                srcAc.AllowSceneEventDispatch = false;
                srcAc.ApplyRootMotion = false;
                srcAc.HasPresentationHistory = false;
                if (m_SourcePreviewAnimator) {
                    srcAc.AnimatorInstance = m_SourcePreviewAnimator;
                } else if (srcAc.AnimatorInstance) {
                    srcAc.AnimatorInstance->Reset();
                    srcAc.AnimatorInstance->Update(0.0f);
                }
            }
        }

        if (m_Skeleton) {
            if (!m_PreviewScene || m_PreviewSceneDirty) {
                RebuildPreviewScene();
            }
            if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
                const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
                if (baked && (!m_RetargetBakedPreviewClip || !m_RetargetTargetAnimator ||
                              m_RetargetTargetAnimator->GetSkeleton() != m_Skeleton)) {
                    m_RetargetBakedPreviewClip = BuildRuntimeClipFromDef(*baked, m_Skeleton);
                    BuildSingleClipPreviewProgramAndAnimator(
                        *baked, m_Skeleton, m_SkeletonDef, m_SkeletonPath,
                        m_RetargetBakedPreviewClip, m_Looping, m_RetargetTargetProgram, m_RetargetTargetAnimator);
                }
                auto& tgtAc = m_PreviewActor.GetComponent<AnimatorComponent>();
                tgtAc.AllowSceneEventDispatch = false;
                tgtAc.ApplyRootMotion = false;
                tgtAc.HasPresentationHistory = false;
                if (m_RetargetTargetAnimator) {
                    m_RetargetTargetAnimator->Reset();
                    m_RetargetTargetAnimator->Update(std::max(0.0f, targetTimeSeconds));
                    tgtAc.AnimatorInstance = m_RetargetTargetAnimator;
                } else if (tgtAc.AnimatorInstance) {
                    tgtAc.AnimatorInstance->Reset();
                    tgtAc.AnimatorInstance->Update(0.0f);
                }
                SyncPreviewSocketProp();
            }
        }
    }

    void AnimationStudioPanel::RecompileControllerForPreview() {
        m_ControllerErrors.clear();
        m_ControllerErrorNodeIds.clear();
        const auto& def = m_ControllerDoc.GetDefinition();
        m_ControllerCompiledRev = m_ControllerDoc.GetCurrentRevision();

        if (!m_Skeleton) {
            if (!def.SkeletonRef.empty()) {
                const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
                    ? m_ControllerDoc.GetFilePath()
                    : PathToUtf8(FileSystem::GetAssetDirectory());
                LoadRigFromReference(def.SkeletonRef, ownerPath);
            }
            if (!m_Skeleton) {
                m_ControllerErrors.push_back("No valid Skeleton bound to AnimatorController.");
                return;
            }
        }

        auto flagErrorStatesFromDiag = [&](const std::string& diagMsg) {
            bool matchedSpecific = false;
            for (const auto& st : def.States) {
                const bool hitId = (!st.Id.empty() && diagMsg.find(st.Id) != std::string::npos);
                const bool hitName = (!st.Name.empty() && diagMsg.find(st.Name) != std::string::npos);
                const bool hitClip = (!st.MotionAssetRef.empty() && diagMsg.find(st.MotionAssetRef) != std::string::npos);
                bool hitPoint = false;
                for (const auto& bp : st.BlendPoints) {
                    if (!bp.ClipRef.empty() && diagMsg.find(bp.ClipRef) != std::string::npos) {
                        hitPoint = true;
                        break;
                    }
                }
                if (hitId || hitName || hitClip || hitPoint) {
                    if (std::find(m_ControllerErrorNodeIds.begin(), m_ControllerErrorNodeIds.end(), st.Id) == m_ControllerErrorNodeIds.end()) {
                        m_ControllerErrorNodeIds.push_back(st.Id);
                    }
                    matchedSpecific = true;
                }
            }
            if (!matchedSpecific && !def.States.empty()) {
                const AnimationId& fallbackId = !def.EntryStateId.empty() ? def.EntryStateId : def.States.front().Id;
                if (std::find(m_ControllerErrorNodeIds.begin(), m_ControllerErrorNodeIds.end(), fallbackId) == m_ControllerErrorNodeIds.end()) {
                    m_ControllerErrorNodeIds.push_back(fallbackId);
                }
            }
        };

        std::vector<std::string> errs;
        if (!def.Validate(&errs)) {
            for (const auto& e : errs) {
                flagErrorStatesFromDiag(e);
            }
            m_ControllerErrors = std::move(errs);
            return; // Keep last valid program active in preview.
        }

        const uint64_t semHash = def.ComputeSemanticHash();
        if (m_LastValidProgram && m_PreviewControllerAnimator &&
            m_LastValidProgram->Rig == m_Skeleton &&
            m_LastValidProgram->SemanticRevision == semHash) {
            return; // Layout-only edit: preserve live playback, phase, and program instance!
        }

        std::string compileDiag;
        const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
            ? m_ControllerDoc.GetFilePath()
            : PathToUtf8(m_SkeletonPath);
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(def, m_Skeleton, ownerPath, &compileDiag);
        if (!sm || !sm->GetCompiledProgram()) {
            const std::string errStr = compileDiag.empty() ? "Controller compilation failed" : compileDiag;
            flagErrorStatesFromDiag(errStr);
            m_ControllerErrors.push_back(errStr);
            return; // Retain last valid CompiledControllerProgram.
        }

        m_LastValidProgram = sm->GetCompiledProgram();
        m_PreviewControllerAnimator = std::make_shared<Animator>(m_Skeleton);
        m_PreviewControllerAnimator->SetStateMachine(sm);
        m_PreviewControllerAnimator->Reset();
        for (const auto& p : def.Parameters) {
            if (p.Type == AnimatorParameterType::Float) {
                auto it = m_PreviewFloatCache.find(p.Name);
                if (it != m_PreviewFloatCache.end()) m_PreviewControllerAnimator->SetFloat(p.Name, it->second);
            } else if (p.Type == AnimatorParameterType::Int) {
                auto it = m_PreviewIntCache.find(p.Name);
                if (it != m_PreviewIntCache.end()) m_PreviewControllerAnimator->SetInt(p.Name, it->second);
            } else if (p.Type == AnimatorParameterType::Bool) {
                auto it = m_PreviewBoolCache.find(p.Name);
                if (it != m_PreviewBoolCache.end()) m_PreviewControllerAnimator->SetBool(p.Name, it->second);
            }
        }
        m_PreviewControllerAnimator->Update(0.0f);

        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            ac.AllowSceneEventDispatch = false;
            ac.ApplyRootMotion = false;
            ac.HasPresentationHistory = false;
            ac.AnimatorInstance = m_PreviewControllerAnimator;
        }
        SyncPreviewSocketProp();
    }

    void AnimationStudioPanel::RefreshControllerAfterUndoRedo() {
        m_ControllerCompiledRev = 0;
        if (m_Mode == AnimationStudioMode::Controller) {
            RecompileControllerForPreview();
        }
    }

    void AnimationStudioPanel::AdvancePreviewPose(float dt) {
        if (!m_PreviewScene || !m_PreviewActor) return;
        auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
        ac.AllowSceneEventDispatch = false;
        ac.ApplyRootMotion = false;

        if (m_Mode == AnimationStudioMode::Clip) {
            if (m_Playing && dt > 0.0f) {
                SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt * m_PlaybackSpeed);
            } else {
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            }
        } else if (m_Mode == AnimationStudioMode::Controller) {
            if (m_ControllerCompiledRev != m_ControllerDoc.GetCurrentRevision()) {
                RecompileControllerForPreview();
            }
            if (m_PreviewControllerAnimator) {
                ac.AnimatorInstance = m_PreviewControllerAnimator;
                if (m_Playing && dt > 0.0f) {
                    StepControllerPreview(dt * m_PlaybackSpeed);
                } else {
                    SyncPreviewSocketProp();
                }
            }
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            if (m_RetargetEvaluatedRev != m_RetargetDoc.GetCurrentRevision()) {
                EvaluateRetargetPreview();
            }
            if (m_Playing && dt > 0.0f) {
                SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt * m_PlaybackSpeed);
            } else {
                UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
            }
        } else if (m_Mode == AnimationStudioMode::Rig) {
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                ac.AnimatorInstance->Update(0.0f);
            }
            SyncPreviewSocketProp();
        }
    }

    void AnimationStudioPanel::EnsurePrimaryPreviewTargets(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(32u, width);
        m_PreviewHeight = std::max(32u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_PreviewRHIViewport) {
                    InitRHI(m_ImGuiLayer);
                } else if (m_PreviewRHIViewport->GetWidth() != m_PreviewWidth ||
                           m_PreviewRHIViewport->GetHeight() != m_PreviewHeight) {
                    m_PreviewRHIViewport->Resize(m_PreviewWidth, m_PreviewHeight);
                }
            } else {
                const auto settings = BuildStudioPreviewSettings(m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);
                const auto authoredFog = m_PreviewScene ? ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
                const auto authoredDDGI = m_PreviewScene ? ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
                ConfigureHeadlessPreviewTargets(
                    m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings,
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

    void AnimationStudioPanel::EnsureSourcePreviewTargets(uint32_t width, uint32_t height) {
        m_SourcePreviewWidth = std::max(32u, width);
        m_SourcePreviewHeight = std::max(32u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_SourcePreviewRHIViewport) {
                    m_SourcePreviewRHIViewport = std::make_unique<RHIViewportDescriptor>();
                    RHIViewportDesc desc;
                    desc.Width = m_SourcePreviewWidth;
                    desc.Height = m_SourcePreviewHeight;
                    desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                    desc.EnableDepth = true;
                    desc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
                    desc.DebugName = "AnimationStudioSourcePreview";
                    m_SourcePreviewRHIViewport->Init(m_ImGuiLayer, desc);
                } else if (m_SourcePreviewRHIViewport->GetWidth() != m_SourcePreviewWidth ||
                           m_SourcePreviewRHIViewport->GetHeight() != m_SourcePreviewHeight) {
                    m_SourcePreviewRHIViewport->Resize(m_SourcePreviewWidth, m_SourcePreviewHeight);
                }
            } else {
                const auto settings = BuildStudioPreviewSettings(m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);
                ConfigureHeadlessPreviewTargets(
                    m_SourceHeadlessPreviewTargets, m_SourcePreviewWidth, m_SourcePreviewHeight, settings, nullptr, nullptr);
            }
        } else if (Window::HasActiveContext()) {
            if (!m_SourcePreviewFramebuffer ||
                m_SourcePreviewFramebuffer->GetSpecification().Width != m_SourcePreviewWidth ||
                m_SourcePreviewFramebuffer->GetSpecification().Height != m_SourcePreviewHeight) {
                FramebufferSpecification spec;
                spec.Width = m_SourcePreviewWidth;
                spec.Height = m_SourcePreviewHeight;
                m_SourcePreviewFramebuffer = Framebuffer::Create(spec);
            }
        }
    }

    PerspectiveCamera AnimationStudioPanel::BuildOrbitCamera(float aspect,
                                                                 const glm::vec3& center,
                                                                 float radius,
                                                                 float yawDeg,
                                                                 float pitchDeg,
                                                                 float zoom,
                                                                 const glm::vec3& panOffset) const {
        const float distance = std::max(0.6f, radius * 2.5f) * zoom;
        const float radYaw = glm::radians(yawDeg);
        const float radPitch = glm::radians(pitchDeg);
        const glm::vec3 target = center + panOffset;
        glm::vec3 eye;
        eye.x = target.x + distance * std::cos(radPitch) * std::sin(radYaw);
        eye.y = target.y + distance * std::sin(radPitch);
        eye.z = target.z + distance * std::cos(radPitch) * std::cos(radYaw);

        const float nearClip = std::clamp(distance * 0.005f, 0.01f, 0.5f);
        const float farClip = std::max(200.0f, distance * 10.0f + radius * 4.0f);
        PerspectiveCamera cam(45.0f, std::max(0.05f, aspect), nearClip, farClip);
        cam.SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)), eye);
        return cam;
    }

    PerspectiveCamera AnimationStudioPanel::BuildPreviewCamera(float aspect,
                                                                   const glm::vec3& center,
                                                                   float radius) const {
        return BuildOrbitCamera(aspect, center, radius, m_CameraYaw, m_CameraPitch, m_CameraZoom, m_CameraPanOffset);
    }

    namespace {
        void AppendSkeletonDebugLines(std::vector<RenderDebugLine>& outLines,
                                      const Skeleton* skel,
                                      const Scene* scene,
                                      Entity actor,
                                      const std::vector<glm::mat4>& globals,
                                      float focusRadius,
                                      bool showBones,
                                      bool showAABBs,
                                      const std::string& selectedBone,
                                      const std::string& hoveredBone,
                                      const glm::vec4& defaultColor) {
            if (!skel) return;
            const glm::mat4 worldMat = (scene && actor) ? scene->GetWorldTransform(actor) : glm::mat4(1.0f);
            const auto& bones = skel->GetBones();

            if (showBones) {
                const float markerRadius = std::clamp(focusRadius * 0.025f, 0.015f, 0.06f);
                for (size_t i = 0; i < bones.size() && i < globals.size(); ++i) {
                    const glm::vec3 jointPos = glm::vec3(worldMat * globals[i][3]);
                    const bool selected = (!selectedBone.empty() && bones[i].Name == selectedBone);
                    const bool hovered = (!hoveredBone.empty() && bones[i].Name == hoveredBone);
                    const glm::vec4 col = selected
                        ? glm::vec4(1.0f, 0.85f, 0.20f, 1.0f)
                        : (hovered ? glm::vec4(1.0f, 0.95f, 0.65f, 1.0f) : defaultColor);
                    AppendWireCross(outLines, jointPos, selected ? markerRadius * 1.45f : markerRadius, col);
                    const int parentIdx = bones[i].ParentID;
                    if (parentIdx >= 0 && parentIdx < static_cast<int>(globals.size())) {
                        const glm::vec3 p0 = glm::vec3(worldMat * globals[parentIdx][3]);
                        if (glm::length(jointPos - p0) > 1e-5f) {
                            outLines.push_back({ nullptr, p0, jointPos, col });
                        }
                    }
                }
            }
            if (showAABBs && scene && actor && actor.HasComponent<SkeletalMeshComponent>()) {
                const auto& skm = actor.GetComponent<SkeletalMeshComponent>();
                if (skm.Mesh) {
                    const auto bounds = skm.Mesh->GetJointBounds();
                    for (size_t i = 0; i < bounds.size() && i < globals.size() && i < bones.size(); ++i) {
                        if (!bounds[i].Valid) continue;
                        const bool selected = (!selectedBone.empty() && bones[i].Name == selectedBone);
                        const glm::vec4 col = selected ? glm::vec4(1.0f, 0.55f, 0.15f, 1.0f) : glm::vec4(0.45f, 0.70f, 0.35f, 0.7f);
                        AppendWireAABB(outLines, worldMat * globals[i], bounds[i].Min, bounds[i].Max, col);
                    }
                }
            }
        }
    }

    void AnimationStudioPanel::ComputePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const {
        if (!m_Skeleton) return;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        AppendSkeletonDebugLines(
            outLines, m_Skeleton.get(), m_PreviewScene.get(), m_PreviewActor, globals,
            m_PreviewFocusRadius, m_ShowBones, m_ShowInfluenceAABBs,
            m_SelectedBoneName, m_HoveredBoneName, glm::vec4(0.25f, 0.85f, 0.95f, 1.0f));

        if (m_TestSocketEnabled) {
            glm::mat4 socketWorld(1.0f);
            if (GetPreviewSocketWorldTransform(socketWorld)) {
                AppendWireTriad(outLines, socketWorld, std::clamp(m_PreviewFocusRadius * 0.12f, 0.08f, 0.25f));
            }
        }
    }

    void AnimationStudioPanel::ComputeSourcePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const {
        if (!m_SourceSkeleton) return;
        const std::vector<glm::mat4> globals = GetCurrentSourcePreviewGlobalMatrices();
        AppendSkeletonDebugLines(
            outLines, m_SourceSkeleton.get(), m_SourcePreviewScene.get(), m_SourcePreviewActor, globals,
            m_SourceFocusRadius, m_ShowBones, m_ShowInfluenceAABBs,
            {}, {}, glm::vec4(0.95f, 0.65f, 0.25f, 1.0f));
    }

    bool AnimationStudioPanel::RenderPreviewToTarget() {
        if (m_PreviewSceneDirty || !m_PreviewScene) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) {
            m_PreviewDiagnostic = "Preview scene unavailable";
            return false;
        }

        const float dt = ImGui::GetCurrentContext() ? std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) : 0.0f;
        AdvancePreviewPose(m_Playing ? dt : 0.0f);

        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera camera = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const SceneRenderSettings settings = BuildStudioPreviewSettings(
            m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);

        EnsurePrimaryPreviewTargets(m_PreviewWidth, m_PreviewHeight);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_PreviewWidth;
        request.Height = m_PreviewHeight;
        request.Camera = camera;
        request.CameraCut = true;
        request.DeltaTime = dt > 0.0f ? dt : (1.0f / 60.0f);
        request.Settings = settings;
        request.Name = "AnimationStudioPreview";
        ComputePreviewDebugLines(request.ExtraDebugLines);

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
                if (!m_PreviewRHIViewport->SetRenderOptions(settings, nullptr, nullptr, false)) {
                    m_PreviewDiagnostic = "Animation preview viewport target configuration failed";
                    return false;
                }
                request.ColorTarget = m_PreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_PreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_PreviewRHIViewport->GetTargets();
            } else if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
                request.ColorTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_HeadlessPreviewTargets;
            } else {
                m_PreviewDiagnostic = "Animation preview RHI target unavailable";
                return false;
            }
        } else if (m_PreviewFramebuffer) {
            request.GLTargetFBO = m_PreviewFramebuffer;
        } else {
            m_PreviewDiagnostic = "No GPU rendering context available";
            return false;
        }

        m_LastPreviewResult = RenderService::Get().RenderView(*m_PreviewScene, request);
        m_PreviewDiagnostic = m_LastPreviewResult.ErrorMessage;
        if (m_LastPreviewResult.Success) {
            ++m_PreviewRenderCount;
        }
        return m_LastPreviewResult.Success;
    }

    bool AnimationStudioPanel::RenderSourcePreviewToTarget() {
        if (m_Mode != AnimationStudioMode::Retarget) {
            return false;
        }
        if (m_SourcePreviewSceneDirty || !m_SourcePreviewScene) {
            RebuildSourcePreviewScene();
        }
        if (!m_SourcePreviewScene) {
            m_LastSourcePreviewResult = {};
            m_LastSourcePreviewResult.ErrorMessage = "Source preview scene unavailable";
            return false;
        }

        UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);

        EnsureSourcePreviewTargets(m_SourcePreviewWidth, m_SourcePreviewHeight);
        const float aspect = static_cast<float>(m_SourcePreviewWidth) / static_cast<float>(std::max(1u, m_SourcePreviewHeight));
        const SceneRenderSettings settings = BuildStudioPreviewSettings(
            m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_SourcePreviewWidth;
        request.Height = m_SourcePreviewHeight;
        request.Camera = m_RetargetSyncCamera
            ? BuildOrbitCamera(aspect, m_SourceFocusCenter, m_SourceFocusRadius, m_CameraYaw, m_CameraPitch, m_CameraZoom, m_CameraPanOffset)
            : BuildOrbitCamera(aspect, m_SourceFocusCenter, m_SourceFocusRadius, m_SourceCameraYaw, m_SourceCameraPitch, m_SourceCameraZoom, m_SourceCameraPanOffset);
        request.CameraCut = true;
        request.DeltaTime = 1.0f / 60.0f;
        request.Settings = settings;
        request.Name = "AnimationStudioSourcePreview";
        ComputeSourcePreviewDebugLines(request.ExtraDebugLines);

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_SourcePreviewRHIViewport && m_SourcePreviewRHIViewport->IsValid()) {
                if (!m_SourcePreviewRHIViewport->SetRenderOptions(settings, nullptr, nullptr, false)) return false;
                request.ColorTarget = m_SourcePreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_SourcePreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_SourcePreviewRHIViewport->GetTargets();
            } else if (m_SourceHeadlessPreviewTargets && m_SourceHeadlessPreviewTargets->IsValid()) {
                request.ColorTarget = m_SourceHeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_SourceHeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_SourceHeadlessPreviewTargets;
            } else {
                return false;
            }
        } else if (m_SourcePreviewFramebuffer) {
            request.GLTargetFBO = m_SourcePreviewFramebuffer;
        } else {
            return false;
        }

        m_LastSourcePreviewResult = RenderService::Get().RenderView(*m_SourcePreviewScene, request);
        if (m_LastSourcePreviewResult.Success) {
            ++m_SourcePreviewRenderCount;
        }
        return m_LastSourcePreviewResult.Success;
    }

    RHI::RHITexture* AnimationStudioPanel::GetPreviewColorTexture() const {
        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            return m_PreviewRHIViewport->GetColorTexture();
        }
        if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            return m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
        }
        return nullptr;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetPreviewSkinningMatrices() const {
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                return ac.AnimatorInstance->GetSkinningMatrices();
            }
        }
        return {};
    }

    bool AnimationStudioPanel::GetPreviewPose(AnimationPose& outPose) const {
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                outPose = ac.AnimatorInstance->GetCurrentPose();
                return true;
            }
        }
        return false;
    }

    void AnimationStudioPanel::SetPreviewSocketTest(bool enabled,
                                                    const std::string& boneName,
                                                    const glm::vec3& localPos,
                                                    const glm::vec3& localRotEulerDeg,
                                                    const glm::vec3& localScale) {
        m_TestSocketEnabled = enabled;
        m_TestSocketBoneName = boneName;
        m_TestSocketOffset = localPos;
        m_TestSocketRotEuler = localRotEulerDeg;
        m_TestSocketScale = localScale;
        if (m_PreviewSceneDirty || !m_PreviewScene) {
            RebuildPreviewScene();
        } else {
            SyncPreviewSocketProp();
        }
    }

    bool AnimationStudioPanel::GetPreviewSocketWorldTransform(glm::mat4& outTransform) const {
        if (!m_Skeleton || m_TestSocketBoneName.empty()) return false;
        const int boneIdx = m_Skeleton->FindBoneIndex(m_TestSocketBoneName);
        if (boneIdx < 0) return false;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        if (static_cast<size_t>(boneIdx) >= globals.size()) return false;
        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const glm::mat4 rotMat = glm::mat4_cast(glm::quat(glm::radians(m_TestSocketRotEuler)));
        const glm::mat4 localOffset = glm::translate(glm::mat4(1.0f), m_TestSocketOffset) * rotMat * glm::scale(glm::mat4(1.0f), m_TestSocketScale);
        outTransform = worldMat * globals[boneIdx] * localOffset;
        return true;
    }

    bool AnimationStudioPanel::ProjectBoneToNormalized(const std::string& boneName, glm::vec2& outNormXY) const {
        if (!m_Skeleton || boneName.empty()) return false;
        const int boneIdx = m_Skeleton->FindBoneIndex(boneName);
        if (boneIdx < 0) return false;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        if (static_cast<size_t>(boneIdx) >= globals.size()) return false;

        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const glm::vec3 wPos = glm::vec3(worldMat * globals[boneIdx][3]);
        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera cam = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const glm::vec4 clip = cam.GetViewProjectionMatrix() * glm::vec4(wPos, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        outNormXY = glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
        return true;
    }

    BonePickResult AnimationStudioPanel::PickPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx) const {
        BonePickResult best;
        if (!m_Skeleton || m_PreviewWidth == 0 || m_PreviewHeight == 0) return best;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        const auto& bones = m_Skeleton->GetBones();
        if (globals.size() < bones.size()) return best;

        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const float widthF = static_cast<float>(m_PreviewWidth);
        const float heightF = static_cast<float>(m_PreviewHeight);
        const float aspect = widthF / std::max(1.0f, heightF);
        const PerspectiveCamera cam = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const glm::mat4 vp = cam.GetViewProjectionMatrix();
        const glm::vec2 clickPx(normX * widthF, normY * heightF);

        struct ProjectedJoint {
            bool Visible = false;
            glm::vec2 ScreenPx{ 0.0f };
            float Depth = 1e9f;
        };
        std::vector<ProjectedJoint> proj(bones.size());
        for (size_t i = 0; i < bones.size(); ++i) {
            const glm::vec3 wPos = glm::vec3(worldMat * globals[i][3]);
            const glm::vec4 clip = vp * glm::vec4(wPos, 1.0f);
            if (clip.w <= 1e-5f) continue;
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            proj[i].Visible = true;
            proj[i].ScreenPx = glm::vec2((ndc.x * 0.5f + 0.5f) * widthF, (0.5f - ndc.y * 0.5f) * heightF);
            proj[i].Depth = ndc.z;
        }

        float bestScore = pickRadiusPx + 1e3f;
        float bestDepth = 1e9f;
        auto consider = [&](int boneIdx, float distPx, float bias, float depth) {
            if (distPx > pickRadiusPx) return;
            const float score = distPx + bias;
            const bool strictlyBetter = (score + 1e-3f < bestScore);
            const bool tieBreak = (std::abs(score - bestScore) <= 1e-3f &&
                (depth + 1e-4f < bestDepth || (std::abs(depth - bestDepth) <= 1e-4f && boneIdx > best.BoneIndex)));
            if (!best.Hit || strictlyBetter || tieBreak) {
                best.Hit = true;
                best.BoneIndex = boneIdx;
                best.BoneName = bones[boneIdx].Name;
                best.ScreenDistancePx = distPx;
                bestScore = score;
                bestDepth = depth;
            }
        };

        for (size_t i = 0; i < bones.size(); ++i) {
            if (!proj[i].Visible) continue;
            // Exact joint marker test (works for root and zero-length bones without division by zero)
            const float jointDist = glm::length(clickPx - proj[i].ScreenPx);
            consider(static_cast<int>(i), jointDist, 0.0f, proj[i].Depth);

            // Parent -> child segment test (weighted slightly behind exact joint center)
            const int parentIdx = bones[i].ParentID;
            if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < bones.size() && proj[parentIdx].Visible) {
                const SegmentDist2D seg = DistancePointToSegment2D(clickPx, proj[parentIdx].ScreenPx, proj[i].ScreenPx);
                const float interpDepth = glm::mix(proj[parentIdx].Depth, proj[i].Depth, seg.T);
                const int segOwner = (seg.T < 0.25f) ? parentIdx : static_cast<int>(i);
                consider(segOwner, seg.DistancePx, 0.75f, interpDepth);
            }
        }
        return best;
    }

    bool AnimationStudioPanel::PickAndSelectPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx) {
        const BonePickResult pick = PickPreviewBoneAtNormalized(normX, normY, pickRadiusPx);
        if (!pick.Hit) return false;
        m_SelectedBoneName = pick.BoneName;
        m_RevealedBoneTrack = pick.BoneName;
        m_ScrollToSelectedTrack = true;
        if (m_Mode == AnimationStudioMode::Clip) {
            m_ClipDoc.SelectChannel(pick.BoneName, AnimationChannelType::Rotation);
        }
        return true;
    }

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

    bool AnimationStudioPanel::SetRetargetSourceSkeleton(const std::filesystem::path& skelPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = skelPath.is_absolute() ? skelPath : FileSystem::ResolveAssetPath(skelPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Source skeleton file not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolved), def, &err) || !BuildAnimationSkeleton(def, &err)) {
            const std::string msg = err.empty() ? "Invalid source skeleton." : err;
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        LoadSourceRigFromReference(PathToUtf8(resolved), {});

        std::string ref;
        if (!FileSystem::MakeAssetReference(resolved, ref)) ref = PathToUtf8(resolved);
        const bool modified = m_RetargetDoc.Modify("Set Source Skeleton", [&](AnimationRetargetProfileDefinition& prof) {
            prof.SourceSkeletonRef = ref;
            prof.SourceRigSignature = m_SourceSkeletonDef.CompatibilitySignature;
            if (!m_SourceSkeletonDef.Bones.empty()) {
                const bool hasRoot = !prof.SourceRootBoneName.empty() && m_SourceSkeleton &&
                                     m_SourceSkeleton->FindBoneIndex(prof.SourceRootBoneName) >= 0;
                if (!hasRoot) prof.SourceRootBoneName = m_SourceSkeletonDef.Bones.front().Name;
            }
            return true;
        }, outError);
        if (!modified) return false;
        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Set Source Skeleton: " + m_SourceSkeletonDef.Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetTargetSkeleton(const std::filesystem::path& skelPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = skelPath.is_absolute() ? skelPath : FileSystem::ResolveAssetPath(skelPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Target skeleton file not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolved), def, &err) || !BuildAnimationSkeleton(def, &err)) {
            const std::string msg = err.empty() ? "Invalid target skeleton." : err;
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        LoadRigFromReference(PathToUtf8(resolved), {});

        std::string ref;
        if (!FileSystem::MakeAssetReference(resolved, ref)) ref = PathToUtf8(resolved);
        const bool modified = m_RetargetDoc.Modify("Set Target Skeleton", [&](AnimationRetargetProfileDefinition& prof) {
            prof.TargetSkeletonRef = ref;
            prof.TargetRigSignature = m_RigSignature;
            if (!m_SkeletonDef.Bones.empty()) {
                const bool hasRoot = !prof.TargetRootBoneName.empty() && m_Skeleton &&
                                     m_Skeleton->FindBoneIndex(prof.TargetRootBoneName) >= 0;
                if (!hasRoot) prof.TargetRootBoneName = m_SkeletonDef.Bones.front().Name;
            }
            return true;
        }, outError);
        if (!modified) return false;
        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Set Target Skeleton: " + m_SkeletonDef.Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetSourceClip(const std::filesystem::path& clipPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = clipPath.is_absolute() ? clipPath : FileSystem::ResolveAssetPath(clipPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Source animation clip not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        AnimationClipDefinition clipDef;
        std::string err;
        if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(resolved), clipDef, &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        if (!m_SourceSkeleton && !clipDef.SkeletonRef.empty()) {
            LoadSourceRigFromReference(clipDef.SkeletonRef, PathToUtf8(resolved));
        }
        if (!m_SourceSkeleton) {
            const std::string msg = "Source skeleton must be bound before assigning a source clip.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!clipDef.CompatibilitySignature.empty() &&
            !m_SourceSkeletonDef.CompatibilitySignature.empty() &&
            clipDef.CompatibilitySignature != m_SourceSkeletonDef.CompatibilitySignature) {
            const std::string msg = "Source clip CompatibilitySignature does not match bound Source Skeleton.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }

        m_SourceClipPath = resolved;
        m_SourceClipDef = std::move(clipDef);
        m_SourceClipRuntime = BuildRuntimeClipFromDef(m_SourceClipDef, m_SourceSkeleton);
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_SourcePreviewTimeSeconds = 0.0f;
        m_RetargetEvaluatedRev = 0;
        if (m_Mode == AnimationStudioMode::Retarget) {
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        m_StatusBanner = "Assigned Source Clip: " + m_SourceClipDef.Name;
        m_StatusIsError = false;
        return true;
    }

    void AnimationStudioPanel::SetRetargetSourceMeshPath(const std::filesystem::path& meshPath) {
        m_SourceMeshPath = meshPath;
        m_SourcePreviewSceneDirty = true;
        if (m_Mode == AnimationStudioMode::Retarget) {
            RebuildSourcePreviewScene();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }

    bool AnimationStudioPanel::AddRetargetMapping(const RetargetJointMapping& mapping, std::string* outError) {
        if (!m_RetargetDoc.AddMapping(mapping, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateRetargetMapping(const RetargetJointMapping& mapping, std::string* outError) {
        if (!m_RetargetDoc.UpdateMapping(mapping, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveRetargetMapping(const AnimationId& mappingId, std::string* outError) {
        if (!m_RetargetDoc.RemoveMapping(mappingId, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        if (m_SelectedMappingId == mappingId) m_SelectedMappingId.clear();
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    size_t AnimationStudioPanel::AutoMapRetargetBones(std::string* outError) {
        if (outError) outError->clear();
        if (!m_SourceSkeleton || !m_Skeleton) {
            const std::string msg = "Both Source Skeleton and Target Skeleton must be loaded to auto-map joints.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return 0;
        }

        const auto& srcBones = m_SourceSkeleton->GetBones();
        const auto& tgtBones = m_Skeleton->GetBones();
        std::vector<RetargetJointMapping> generated;
        std::vector<bool> tgtUsed(tgtBones.size(), false);

        auto tryFindTarget = [&](const std::string& srcName, bool allowSubstring) -> int {
            const std::string sNorm = NormalizeRetargetJointName(srcName);
            const int sSide = DetectJointSide(srcName);
            for (size_t ti = 0; ti < tgtBones.size(); ++ti) {
                if (tgtUsed[ti]) continue;
                const std::string tNorm = NormalizeRetargetJointName(tgtBones[ti].Name);
                const int tSide = DetectJointSide(tgtBones[ti].Name);
                if (sSide != 0 && tSide != 0 && sSide != tSide) continue;
                if (sNorm == tNorm && !sNorm.empty()) return static_cast<int>(ti);
            }
            if (allowSubstring && !sNorm.empty()) {
                for (size_t ti = 0; ti < tgtBones.size(); ++ti) {
                    if (tgtUsed[ti]) continue;
                    const std::string tNorm = NormalizeRetargetJointName(tgtBones[ti].Name);
                    const int tSide = DetectJointSide(tgtBones[ti].Name);
                    if (sSide != tSide) continue;
                    if (tNorm.find(sNorm) != std::string::npos || sNorm.find(tNorm) != std::string::npos) {
                        return static_cast<int>(ti);
                    }
                }
            }
            return -1;
        };

        for (const auto& sb : srcBones) {
            int ti = tryFindTarget(sb.Name, false);
            if (ti < 0) ti = tryFindTarget(sb.Name, true);
            if (ti >= 0) {
                tgtUsed[static_cast<size_t>(ti)] = true;
                RetargetJointMapping m;
                m.MappingId = GenerateAnimationId();
                m.SourceBoneName = sb.Name;
                m.TargetBoneName = tgtBones[static_cast<size_t>(ti)].Name;
                m.ChainRole = InferRetargetChainRole(m.TargetBoneName);
                m.Required = true;
                generated.push_back(std::move(m));
            }
        }
        if (generated.empty()) {
            const std::string msg = "Auto-map found no matching joints between source and target rigs.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return 0;
        }

        const bool ok = m_RetargetDoc.Modify("Auto-Map Retarget Bones", [&](AnimationRetargetProfileDefinition& prof) {
            prof.JointMappings = generated;
            if (!generated.empty()) {
                for (const auto& m : prof.JointMappings) {
                    if (m.ChainRole == RetargetChainRole::Root) {
                        prof.SourceRootBoneName = m.SourceBoneName;
                        prof.TargetRootBoneName = m.TargetBoneName;
                        break;
                    }
                }
            }
            return true;
        }, outError);
        if (!ok) return 0;

        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Auto-mapped " + std::to_string(generated.size()) + " joint pairs.";
        m_StatusIsError = false;
        return generated.size();
    }

    bool AnimationStudioPanel::UpdateRetargetSettings(const std::string& sourceRootBone,
                                                      const std::string& targetRootBone,
                                                      const glm::quat& basisRotation,
                                                      RetargetTransformStrictness strictness,
                                                      RetargetRootTranslationPolicy rootPolicy,
                                                      float rootTranslationScale,
                                                      uint32_t sampleRate,
                                                      bool useExplicitRefPoses,
                                                      std::string* outError) {
        const bool ok = m_RetargetDoc.Modify("Update Retarget Alignment", [&](AnimationRetargetProfileDefinition& prof) {
            prof.SourceRootBoneName = sourceRootBone;
            prof.TargetRootBoneName = targetRootBone;
            prof.SourceToTargetBasisRotation = basisRotation;
            prof.TransformStrictness = strictness;
            prof.RootTranslationPolicy = rootPolicy;
            prof.RootTranslationScale = rootTranslationScale;
            prof.SampleRate = std::max(1u, sampleRate);
            prof.UseExplicitReferencePoses = useExplicitRefPoses;
            return true;
        }, outError);
        if (!ok) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetReferencePoseOverride(bool isSource,
                                                                const std::string& boneName,
                                                                const BoneTransform& localTransform,
                                                                std::string* outError) {
        if (boneName.empty()) {
            if (outError) *outError = "Bone name cannot be empty.";
            return false;
        }
        const bool ok = m_RetargetDoc.Modify("Set Reference Pose Override", [&](AnimationRetargetProfileDefinition& prof) {
            auto& entries = isSource ? prof.SourceReferencePose : prof.TargetReferencePose;
            for (auto& e : entries) {
                if (e.BoneName == boneName) {
                    e.LocalTransform = localTransform;
                    prof.UseExplicitReferencePoses = true;
                    return true;
                }
            }
            entries.push_back({ boneName, localTransform });
            prof.UseExplicitReferencePoses = true;
            return true;
        }, outError);
        if (!ok) return false;
        RefreshRetargetAfterUndoRedo();
        return true;
    }

    bool AnimationStudioPanel::ClearRetargetReferencePoseOverrides(bool isSource, std::string* outError) {
        const bool ok = m_RetargetDoc.Modify("Clear Reference Pose Overrides", [&](AnimationRetargetProfileDefinition& prof) {
            auto& entries = isSource ? prof.SourceReferencePose : prof.TargetReferencePose;
            if (entries.empty()) return false;
            entries.clear();
            if (prof.SourceReferencePose.empty() && prof.TargetReferencePose.empty()) {
                prof.UseExplicitReferencePoses = false;
            }
            return true;
        }, outError);
        if (ok) RefreshRetargetAfterUndoRedo();
        return ok;
    }

    bool AnimationStudioPanel::EvaluateRetargetPreview() {
        m_RetargetEvaluatedRev = m_RetargetDoc.GetCurrentRevision();
        if (!m_SourceSkeleton || !m_Skeleton || !m_SourceClipRuntime) {
            return false;
        }
        RetargetBakeOptions opts;
        opts.OutputClipName = m_BakeOutputNameBuf[0] != '\0'
            ? std::string(m_BakeOutputNameBuf)
            : (m_SourceClipDef.Name.empty() ? "RetargetedClip" : m_SourceClipDef.Name + "_Retargeted");
        if (!m_SourceClipPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceClipPath, opts.SourceClipRef)) {
                opts.SourceClipRef = PathToUtf8(m_SourceClipPath);
            }
        }
        if (!m_SourceSkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, opts.SourceSkeletonRef)) {
                opts.SourceSkeletonRef = PathToUtf8(m_SourceSkeletonPath);
            }
        }
        if (!m_SkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, opts.TargetSkeletonRef)) {
                opts.TargetSkeletonRef = PathToUtf8(m_SkeletonPath);
            }
        }
        if (!m_RetargetDoc.GetFilePath().empty()) {
            const std::filesystem::path profPath = PathFromUtf8(m_RetargetDoc.GetFilePath());
            if (!FileSystem::MakeAssetReference(profPath, opts.RetargetProfileRef)) {
                opts.RetargetProfileRef = m_RetargetDoc.GetFilePath();
            }
        }

        const bool ok = m_RetargetDoc.EvaluatePreviewBake(m_SourceClipDef, m_SourceSkeletonDef, m_SkeletonDef, opts);
        if (ok && m_RetargetDoc.GetLastReadyBakedClip()) {
            m_RetargetBakedPreviewClip.reset();
            m_RetargetTargetProgram.reset();
            m_RetargetTargetAnimator.reset();
        }
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        return ok;
    }

    RetargetBakeResult AnimationStudioPanel::BakeRetargetTargetClip(const std::filesystem::path& outputPath,
                                                                    const std::string& outputClipName,
                                                                    std::string* outError) {
        if (outError) outError->clear();
        RetargetBakeResult failRes;
        if (!m_SourceSkeleton || !m_Skeleton || !m_SourceClipRuntime) {
            failRes.Errors.push_back("Assign Source Skeleton, Target Skeleton, and Source Clip before baking.");
            if (outError) *outError = failRes.Errors.front();
            m_StatusBanner = failRes.Errors.front();
            m_StatusIsError = true;
            return failRes;
        }
        if (outputPath.empty()) {
            failRes.Errors.push_back("Output target clip path cannot be empty.");
            if (outError) *outError = failRes.Errors.front();
            m_StatusBanner = failRes.Errors.front();
            m_StatusIsError = true;
            return failRes;
        }

        RetargetBakeOptions opts;
        opts.OutputClipName = !outputClipName.empty()
            ? outputClipName
            : (m_SourceClipDef.Name.empty() ? PathToUtf8(outputPath.stem()) : m_SourceClipDef.Name + "_Retargeted");
        if (!m_SourceClipPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceClipPath, opts.SourceClipRef)) {
                opts.SourceClipRef = PathToUtf8(m_SourceClipPath);
            }
        }
        if (!m_SourceSkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, opts.SourceSkeletonRef)) {
                opts.SourceSkeletonRef = PathToUtf8(m_SourceSkeletonPath);
            }
        }
        if (!m_SkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, opts.TargetSkeletonRef)) {
                opts.TargetSkeletonRef = PathToUtf8(m_SkeletonPath);
            }
        }
        if (!m_RetargetDoc.GetFilePath().empty()) {
            const std::filesystem::path profPath = PathFromUtf8(m_RetargetDoc.GetFilePath());
            if (!FileSystem::MakeAssetReference(profPath, opts.RetargetProfileRef)) {
                opts.RetargetProfileRef = m_RetargetDoc.GetFilePath();
            }
        }

        const std::filesystem::path absOut = outputPath.is_absolute()
            ? outputPath
            : (FileSystem::GetAssetDirectory() / outputPath);
        RetargetBakeResult res = m_RetargetDoc.BakeAndPublish(
            PathToUtf8(absOut), m_SourceClipDef, m_SourceSkeletonDef, m_SkeletonDef, opts);
        if (!res.Success) {
            const std::string msg = res.Errors.empty() ? "Retarget bake failed." : res.Errors.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return res;
        }

        m_LastBakedClipPath = absOut;
        std::snprintf(m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf), "%s", PathToUtf8(absOut).c_str());
        AssetManager::GetOrCreateMetadata(absOut);
        DiscoverCompatibleClipPaths();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        NotifyPublished(absOut);
        m_StatusBanner = "Baked Target Clip: " + PathToUtf8(absOut.filename());
        m_StatusIsError = false;
        return res;
    }

    bool AnimationStudioPanel::OpenBakedRetargetClipInClipMode(std::string* outError) {
        if (m_LastBakedClipPath.empty() || !FileSystem::Exists(m_LastBakedClipPath)) {
            const std::string msg = "No baked target clip on disk yet.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        const bool ok = OpenAsset(m_LastBakedClipPath, outError);
        if (ok && m_OnOpenClip) {
            m_OnOpenClip(m_LastBakedClipPath);
        }
        return ok;
    }

    bool AnimationStudioPanel::ReloadRetargetDocument(bool discardDirty, std::string* outError) {
        if (m_RetargetDoc.GetFilePath().empty()) {
            m_RetargetDoc.NewProfile("NewRetargetProfile");
            RefreshRetargetAfterUndoRedo();
            return true;
        }
        const LifecycleResult res = m_RetargetDoc.Reload(outError);
        if (res == LifecycleResult::PendingConfirmation) {
            if (!discardDirty) {
                if (outError) *outError = "Retarget profile has unsaved changes.";
                return false;
            }
            if (m_RetargetDoc.ConfirmDiscardAndProceed(outError) != LifecycleResult::Executed) {
                m_RetargetDoc.CancelPendingAction();
                return false;
            }
        } else if (res != LifecycleResult::Executed) {
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        return true;
    }

    void AnimationStudioPanel::RefreshRetargetAfterUndoRedo() {
        m_RetargetEvaluatedRev = 0;
        if (m_Mode == AnimationStudioMode::Retarget) {
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::RenderToolbar() {
        ImGui::BeginGroup();

        // Shared Rig Context Pill
        std::string rigLabel = m_Skeleton ? (m_SkeletonDef.Name + " (" + std::to_string(m_Skeleton->GetBoneCount()) + " joints)") : "No Rig Loaded";
        EditorWidgets::CategoryBadge(rigLabel.c_str(), EditorTheme::CatAnimation, false);
        ImGui::SameLine();

        // Active Document Undo / Redo / Save / Save All
        bool canUndo = false;
        bool canRedo = false;
        bool activeDirty = false;
        if (m_Mode == AnimationStudioMode::Clip) {
            canUndo = m_ClipDoc.CanUndo();
            canRedo = m_ClipDoc.CanRedo();
            activeDirty = m_ClipDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Controller) {
            canUndo = m_ControllerDoc.CanUndo();
            canRedo = m_ControllerDoc.CanRedo();
            activeDirty = m_ControllerDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            canUndo = m_RetargetDoc.CanUndo();
            canRedo = m_RetargetDoc.CanRedo();
            activeDirty = m_RetargetDoc.IsDirty();
        }

        ImGui::BeginDisabled(!canUndo);
        if (ImGui::Button(AXLE_ICON_UNDO "##AnimUndo")) {
            if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Undo()) {
                RepairClipKeySelection();
                m_ClipPreviewRev = 0;
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Undo()) {
                RefreshControllerAfterUndoRedo();
            } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Undo()) {
                RefreshRetargetAfterUndoRedo();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        ImGui::BeginDisabled(!canRedo);
        if (ImGui::Button(AXLE_ICON_REDO "##AnimRedo")) {
            if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Redo()) {
                RepairClipKeySelection();
                m_ClipPreviewRev = 0;
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Redo()) {
                RefreshControllerAfterUndoRedo();
            } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Redo()) {
                RefreshRetargetAfterUndoRedo();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        if (ImGui::Button(activeDirty ? AXLE_ICON_SAVE " Save*" : AXLE_ICON_SAVE " Save")) {
            const auto pathOpt = GetActiveDocumentPath();
            if (pathOpt.has_value() && !pathOpt->empty()) {
                SaveActiveDocument();
            } else {
                const std::filesystem::path root = FileSystem::GetAssetDirectory();
                const std::string picked = FileDialogs::SaveFile("Animation Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(root).c_str(), "axleasset");
                if (!picked.empty()) {
                    if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
                }
            }
        }
        ImGui::SameLine();

        if (ImGui::Button("Save As...")) {
            const std::filesystem::path root = FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::SaveFile("Animation Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(root).c_str(), "axleasset");
            if (!picked.empty()) {
                if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
            }
        }
        if (IsDirty()) {
            ImGui::SameLine();
            if (ImGui::Button(AXLE_ICON_SAVE_ALL " Save All")) {
                SaveAllDocuments();
            }
        }

        // Top-right Unified Persona-Style Mode Switcher: Rig | Clip | Controller | Retarget
        struct ModeBtn { AnimationStudioMode Mode; const char* Text; bool Dirty; };
        const std::array<ModeBtn, 4> modes = {{
            { AnimationStudioMode::Rig,        "Rig",        false },
            { AnimationStudioMode::Clip,       "Clip",       m_ClipDoc.IsDirty() },
            { AnimationStudioMode::Controller, "Controller", m_ControllerDoc.IsDirty() },
            { AnimationStudioMode::Retarget,   "Retarget",   m_RetargetDoc.IsDirty() }
        }};

        float switcherWidth = 280.0f;
        const float availW = ImGui::GetContentRegionAvail().x;
        if (availW > switcherWidth + 20.0f) {
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - switcherWidth);
        } else {
            ImGui::SameLine();
        }

        for (size_t i = 0; i < modes.size(); ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_Mode == modes[i].Mode);
            std::string btnLabel = modes[i].Text;
            if (modes[i].Dirty) btnLabel += "*";
            btnLabel += "##AnimMode_" + std::to_string(static_cast<int>(modes[i].Mode));
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));
            }
            if (ImGui::Button(btnLabel.c_str(), ImVec2(66.0f, 0.0f))) {
                SetMode(modes[i].Mode);
            }
            if (active) ImGui::PopStyleColor(2);
        }

        ImGui::EndGroup();

        if (!m_StatusBanner.empty()) {
            ImGui::TextColored(m_StatusIsError ? EditorTheme::StopRed : EditorTheme::PlayGreen, "%s", m_StatusBanner.c_str());
        }
    }

    void AnimationStudioPanel::RenderTransportBar() {
        ImGui::BeginGroup();
        if (ImGui::Button(m_Playing ? AXLE_ICON_PAUSE " Pause" : AXLE_ICON_PLAY " Play")) {
            m_Playing = !m_Playing;
        }
        ImGui::SameLine();
        if (ImGui::Button(AXLE_ICON_SKIP_FORWARD " ResetPose")) {
            ResetPreviewPose();
        }
        ImGui::SameLine();
        if (ImGui::Button("<Step")) {
            StepFrame(-1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Step>")) {
            StepFrame(1);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &m_Looping);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        ImGui::SliderFloat("Speed", &m_PlaybackSpeed, 0.0f, 3.0f, "%.2fx");
        ImGui::SameLine();
        const float duration = (m_Mode == AnimationStudioMode::Retarget)
            ? std::max(0.001f, m_RetargetDoc.GetLastReadyBakedClip()
                                   ? m_RetargetDoc.GetLastReadyBakedClip()->Duration
                                   : (m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f))
            : std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        ImGui::SetNextItemWidth(140.0f);
        float t = m_PreviewTimeSeconds;
        if (ImGui::SliderFloat("##AnimTimeScrub", &t, 0.0f, duration, "%.3fs")) {
            m_Playing = false;
            SetPreviewTimeSeconds(t);
        }
        ImGui::EndGroup();
    }

    void AnimationStudioPanel::RenderSharedPreviewPane(float width, float height) {
        ImGui::BeginChild("##AnimStudioPreviewPane", ImVec2(width, height), true);
        {
            // Preview Mesh & Debug Overlays Header
            ImGui::TextDisabled("Mesh:");
            ImGui::SameLine();
            std::string curMeshLabel = m_PreviewMeshPath.empty() ? "<None>" : PathToUtf8(m_PreviewMeshPath.filename());
            ImGui::SetNextItemWidth(180.0f);
            if (ImGui::BeginCombo("##AnimPreviewMeshCombo", curMeshLabel.c_str())) {
                for (const auto& candidate : m_CompatibleMeshPaths) {
                    const bool selected = PathsReferToSameFile(candidate, m_PreviewMeshPath);
                    const std::string itemName = PathToUtf8(candidate.filename());
                    if (ImGui::Selectable(itemName.c_str(), selected)) {
                        SetPreviewMeshPath(candidate);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Bones", &m_ShowBones);
            ImGui::SameLine();
            ImGui::Checkbox("AABBs", &m_ShowInfluenceAABBs);
            ImGui::SameLine();
            if (ImGui::Checkbox("Pedestal", &m_ShowPedestal)) m_PreviewSceneDirty = true;
            ImGui::SameLine();
            if (ImGui::Button("Focus")) FocusPreviewBounds();

            ImVec2 viewSize = ImGui::GetContentRegionAvail();
            viewSize.y = std::max(64.0f, viewSize.y - 34.0f);
            if (viewSize.x >= 32.0f && viewSize.y >= 32.0f) {
                SetPreviewSize(static_cast<uint32_t>(viewSize.x), static_cast<uint32_t>(viewSize.y));
                RenderPreviewToTarget();

                bool drawn = false;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_PreviewRHIViewport && m_PreviewRHIViewport->GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_PreviewRHIViewport->GetImTextureID(), viewSize);
                    drawn = true;
                } else if (m_PreviewFramebuffer) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_PreviewFramebuffer->GetColorAttachmentRendererID();
                    if (m_DeferredRelease) m_DeferredRelease([owner = m_PreviewFramebuffer] {});
                    ImGui::Image(texID, viewSize, ImVec2(0, 1), ImVec2(1, 0));
                    drawn = true;
                } else {
                    ImGui::Dummy(viewSize);
                }

                const ImVec2 imgMin = ImGui::GetItemRectMin();
                const ImVec2 imgMax = ImGui::GetItemRectMax();
                const ImVec2 imgSize(imgMax.x - imgMin.x, imgMax.y - imgMin.y);
                const bool hovered = ImGui::IsItemHovered();
                const ImGuiIO& io = ImGui::GetIO();
                m_CameraNavigating = false;

                if (hovered) {
                    const bool altDrag = io.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || altDrag) {
                        const ImGuiMouseButton btn = altDrag ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
                        const ImVec2 delta = ImGui::GetMouseDragDelta(btn);
                        ImGui::ResetMouseDragDelta(btn);
                        m_CameraYaw += delta.x * 0.45f;
                        m_CameraPitch = std::clamp(m_CameraPitch + delta.y * 0.45f, -85.0f, 85.0f);
                        m_CameraNavigating = true;
                        m_ViewportClickDown = false;
                    }
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                        const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Middle);
                        ImGui::ResetMouseDragDelta(ImGuiMouseButton_Middle);
                        m_CameraPanOffset.y += delta.y * 0.005f;
                        m_CameraNavigating = true;
                        m_ViewportClickDown = false;
                    }
                    const float wheel = io.MouseWheel;
                    if (std::abs(wheel) > 1e-3f) {
                        m_CameraZoom = std::clamp(m_CameraZoom * (1.0f - wheel * 0.1f), 0.2f, 5.0f);
                    }
                }

                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt &&
                    !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                    m_ViewportClickDown = true;
                    m_ViewportClickMoved = false;
                    m_ViewportClickStartPos = io.MousePos;
                }
                if (m_ViewportClickDown && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    const float dx = io.MousePos.x - m_ViewportClickStartPos.x;
                    const float dy = io.MousePos.y - m_ViewportClickStartPos.y;
                    if (io.KeyAlt || (dx * dx + dy * dy) >= 16.0f) {
                        m_ViewportClickMoved = true;
                    }
                }
                if (m_ViewportClickDown && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                    if (!m_ViewportClickMoved && !io.KeyAlt && !m_CameraNavigating && imgSize.x > 1.0f && imgSize.y > 1.0f) {
                        const float nx = (io.MousePos.x - imgMin.x) / imgSize.x;
                        const float ny = (io.MousePos.y - imgMin.y) / imgSize.y;
                        PickAndSelectPreviewBoneAtNormalized(nx, ny);
                    }
                    m_ViewportClickDown = false;
                    m_ViewportClickMoved = false;
                }

                if (hovered && !m_CameraNavigating && imgSize.x > 1.0f && imgSize.y > 1.0f) {
                    const float nx = (io.MousePos.x - imgMin.x) / imgSize.x;
                    const float ny = (io.MousePos.y - imgMin.y) / imgSize.y;
                    const BonePickResult hoverPick = PickPreviewBoneAtNormalized(nx, ny);
                    m_HoveredBoneName = hoverPick.Hit ? hoverPick.BoneName : std::string{};
                } else {
                    m_HoveredBoneName.clear();
                }
            }

            RenderTransportBar();
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRigMode(float height) {
        ImGui::BeginChild("##AnimRigInspector", ImVec2(0.0f, height), true);
        ImGui::TextColored(EditorTheme::CatAnimation, "Rig & Skeleton Hierarchy");
        ImGui::Separator();
        if (!m_Skeleton) {
            ImGui::TextDisabled("Open a Skeleton or SkeletalMesh .axleasset to inspect joints.");
            ImGui::EndChild();
            return;
        }

        const auto& bones = m_Skeleton->GetBones();
        ImGui::Text("Skeleton: %s  |  Joints: %zu / %zu",
                    m_SkeletonDef.Name.c_str(), bones.size(), Skeleton::MaxSupportedJoints);
        ImGui::TextDisabled("Signature: %s", m_RigSignature.c_str());

        ImGui::Checkbox("Show Bones##Rig", &m_ShowBones);
        ImGui::SameLine();
        ImGui::Checkbox("Influence AABBs##Rig", &m_ShowInfluenceAABBs);

        EditorWidgets::SearchInput("##RigBoneSearch", m_RigSearchBuf, sizeof(m_RigSearchBuf), "Search joints...");

        std::string searchLower = m_RigSearchBuf;
        std::transform(searchLower.begin(), searchLower.end(), searchLower.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::vector<std::vector<int>> children(bones.size());
        std::vector<int> roots;
        for (size_t i = 0; i < bones.size(); ++i) {
            const int p = bones[i].ParentID;
            if (p >= 0 && static_cast<size_t>(p) < bones.size()) {
                children[p].push_back(static_cast<int>(i));
            } else {
                roots.push_back(static_cast<int>(i));
            }
        }

        std::vector<uint8_t> subtreeMatches(bones.size(), 1);
        if (!searchLower.empty()) {
            std::fill(subtreeMatches.begin(), subtreeMatches.end(), 0);
            for (int i = static_cast<int>(bones.size()) - 1; i >= 0; --i) {
                std::string nameLower = bones[i].Name;
                std::transform(nameLower.begin(), nameLower.end(), nameLower.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                bool match = (nameLower.find(searchLower) != std::string::npos);
                if (!match) {
                    for (int ch : children[i]) {
                        if (subtreeMatches[ch]) { match = true; break; }
                    }
                }
                subtreeMatches[i] = match ? 1 : 0;
            }
        }

        const float treeH = std::clamp(height * 0.36f, 110.0f, 260.0f);
        ImGui::BeginChild("##RigJointTree", ImVec2(0.0f, treeH), true);
        auto drawNode = [&](auto&& self, int boneIdx) -> void {
            if (boneIdx < 0 || static_cast<size_t>(boneIdx) >= bones.size() || !subtreeMatches[boneIdx]) return;
            const auto& bone = bones[boneIdx];
            const bool selected = (!m_SelectedBoneName.empty() && m_SelectedBoneName == bone.Name);
            const bool hasVisibleChildren = std::any_of(children[boneIdx].begin(), children[boneIdx].end(),
                [&](int c) { return subtreeMatches[c] != 0; });
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (!hasVisibleChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
            if (selected) flags |= ImGuiTreeNodeFlags_Selected;
            if (!searchLower.empty()) flags |= ImGuiTreeNodeFlags_DefaultOpen;

            const std::string label = "[" + std::to_string(boneIdx) + "] " + bone.Name + "##BoneNode_" + std::to_string(boneIdx);
            const bool opened = ImGui::TreeNodeEx(label.c_str(), flags);
            if (ImGui::IsItemClicked()) {
                m_SelectedBoneName = bone.Name;
            }
            if (hasVisibleChildren && opened) {
                for (int ch : children[boneIdx]) self(self, ch);
                ImGui::TreePop();
            }
        };
        for (int r : roots) drawNode(drawNode, r);
        ImGui::EndChild();

        // Selected Joint Inspection & Influence AABB
        if (ImGui::CollapsingHeader("Selected Joint Details", ImGuiTreeNodeFlags_DefaultOpen)) {
            const int selIdx = m_SelectedBoneName.empty() ? 0 : m_Skeleton->FindBoneIndex(m_SelectedBoneName);
            if (selIdx >= 0 && static_cast<size_t>(selIdx) < bones.size()) {
                const auto& b = bones[selIdx];
                ImGui::Text("Bone: %s  (index=%d, parent=%d, children=%zu)",
                            b.Name.c_str(), selIdx, b.ParentID, b.Children.size());
                BoneTransform bind;
                b.GetBindTransform(bind);
                ImGui::TextDisabled("Bind Pos: (%.3f, %.3f, %.3f) | Scale: (%.3f, %.3f, %.3f)",
                                    bind.Translation.x, bind.Translation.y, bind.Translation.z,
                                    bind.Scale.x, bind.Scale.y, bind.Scale.z);
                const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
                if (static_cast<size_t>(selIdx) < globals.size()) {
                    const glm::vec3 gPos(globals[selIdx][3]);
                    ImGui::TextDisabled("Posed Model Pos: (%.3f, %.3f, %.3f)", gPos.x, gPos.y, gPos.z);
                }
                if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
                    const auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
                    if (skm.Mesh && static_cast<size_t>(selIdx) < skm.Mesh->GetJointBounds().size()) {
                        const auto& jb = skm.Mesh->GetJointBounds()[selIdx];
                        if (jb.Valid) {
                            ImGui::TextDisabled("Influence AABB: [%.3f,%.3f,%.3f]..[%.3f,%.3f,%.3f]",
                                                jb.Min.x, jb.Min.y, jb.Min.z, jb.Max.x, jb.Max.y, jb.Max.z);
                        } else {
                            ImGui::TextDisabled("Influence AABB: <no weighted vertices>");
                        }
                    }
                }
            }
        }

        // SkeletalMesh Slots
        if (ImGui::CollapsingHeader("SkeletalMesh & Material Slots", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_PreviewMeshPath.empty()) {
                ImGui::TextDisabled("No preview SkeletalMesh selected.");
            } else {
                ImGui::TextDisabled("Geometry: %s", m_PreviewMeshDef.GeometryRef.c_str());
                ImGui::Text("Material Slots: %zu", m_PreviewMeshDef.MaterialSlots.size());
                for (size_t s = 0; s < m_PreviewMeshDef.MaterialSlots.size(); ++s) {
                    const auto& slot = m_PreviewMeshDef.MaterialSlots[s];
                    ImGui::BulletText("[%zu] %s (id=%s) -> %s",
                                      s, slot.Name.c_str(), slot.Id.c_str(),
                                      slot.DefaultMaterialRef.empty() ? "<default>" : slot.DefaultMaterialRef.c_str());
                }
            }
        }

        // Socket Preview Tester
        if (ImGui::CollapsingHeader("Socket Preview Attachment", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool changed = ImGui::Checkbox("Enable Socket Prop##RigSock", &m_TestSocketEnabled);
            if (m_TestSocketBoneName.empty() && !bones.empty()) {
                m_TestSocketBoneName = !m_SelectedBoneName.empty() ? m_SelectedBoneName : bones.front().Name;
            }
            if (ImGui::BeginCombo("Target Bone##RigSock", m_TestSocketBoneName.c_str())) {
                for (const auto& b : bones) {
                    const bool sel = (b.Name == m_TestSocketBoneName);
                    if (ImGui::Selectable(b.Name.c_str(), sel)) {
                        m_TestSocketBoneName = b.Name;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            changed |= ImGui::DragFloat3("Local Pos##RigSock", glm::value_ptr(m_TestSocketOffset), 0.01f);
            changed |= ImGui::DragFloat3("Local Rot (deg)##RigSock", glm::value_ptr(m_TestSocketRotEuler), 0.5f);
            changed |= ImGui::DragFloat3("Local Scale##RigSock", glm::value_ptr(m_TestSocketScale), 0.005f, 0.01f, 2.0f);
            if (changed) {
                SyncPreviewSocketProp();
            }
        }

        ImGui::EndChild();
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

    void AnimationStudioPanel::RenderSourcePreviewPane(float width, float height) {
        ImGui::BeginChild("##AnimSourcePreviewPane", ImVec2(width, height), true);
        {
            ImGui::TextColored(EditorTheme::CatAnimation, "Source Rig Preview");
            ImGui::SameLine();
            std::string curSrcMesh = m_SourceMeshPath.empty() ? "<None>" : PathToUtf8(m_SourceMeshPath.filename());
            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::BeginCombo("##RetargetSrcMeshCombo", curSrcMesh.c_str())) {
                for (const auto& candidate : m_CompatibleSourceMeshPaths) {
                    const bool selected = PathsReferToSameFile(candidate, m_SourceMeshPath);
                    if (ImGui::Selectable(PathToUtf8(candidate.filename()).c_str(), selected)) {
                        SetRetargetSourceMeshPath(candidate);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Sync Play", &m_RetargetSyncPlayback);
            ImGui::SameLine();
            ImGui::Checkbox("Sync Cam", &m_RetargetSyncCamera);

            ImVec2 viewSize = ImGui::GetContentRegionAvail();
            viewSize.y = std::max(64.0f, viewSize.y - 34.0f);
            if (viewSize.x >= 32.0f && viewSize.y >= 32.0f) {
                SetSourcePreviewSize(static_cast<uint32_t>(viewSize.x), static_cast<uint32_t>(viewSize.y));
                RenderSourcePreviewToTarget();

                if (RHI::RHIDevice::Get().IsNativeReady() &&
                    m_SourcePreviewRHIViewport && m_SourcePreviewRHIViewport->GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_SourcePreviewRHIViewport->GetImTextureID(), viewSize);
                } else if (m_SourcePreviewFramebuffer) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_SourcePreviewFramebuffer->GetColorAttachmentRendererID();
                    if (m_DeferredRelease) m_DeferredRelease([owner = m_SourcePreviewFramebuffer] {});
                    ImGui::Image(texID, viewSize, ImVec2(0, 1), ImVec2(1, 0));
                } else {
                    ImGui::Dummy(viewSize);
                }

                if (!m_RetargetSyncCamera && ImGui::IsItemHovered()) {
                    const ImGuiIO& io = ImGui::GetIO();
                    const bool altDrag = io.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || altDrag) {
                        const ImGuiMouseButton btn = altDrag ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
                        const ImVec2 delta = ImGui::GetMouseDragDelta(btn);
                        ImGui::ResetMouseDragDelta(btn);
                        m_SourceCameraYaw += delta.x * 0.45f;
                        m_SourceCameraPitch = std::clamp(m_SourceCameraPitch + delta.y * 0.45f, -85.0f, 85.0f);
                    }
                    const float wheel = io.MouseWheel;
                    if (std::abs(wheel) > 1e-3f) {
                        m_SourceCameraZoom = std::clamp(m_SourceCameraZoom * (1.0f - wheel * 0.1f), 0.2f, 5.0f);
                    }
                }
            }

            const float srcDur = std::max(0.001f, m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f);
            float srcT = m_SourcePreviewTimeSeconds;
            ImGui::SetNextItemWidth(std::max(120.0f, width - 85.0f));
            if (ImGui::SliderFloat("##SrcTimeScrub", &srcT, 0.0f, srcDur, "Src %.3fs")) {
                m_Playing = false;
                SetSourcePreviewTimeSeconds(srcT);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.2fs", srcDur);
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRetargetSetupTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        ImGui::Text("Profile: %s", def.Name.c_str());
        ImGui::TextDisabled("Source Skel: %s", m_SourceSkeletonPath.empty() ? "<Unassigned>" : PathToUtf8(m_SourceSkeletonPath.filename()).c_str());
        ImGui::TextDisabled("Target Skel: %s", m_SkeletonPath.empty() ? "<Unassigned>" : PathToUtf8(m_SkeletonPath.filename()).c_str());

        if (ImGui::Button("Pick Source Skeleton...")) {
            const auto dir = !m_SourceSkeletonPath.empty() ? m_SourceSkeletonPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Skeleton Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetSourceSkeleton(PathFromUtf8(picked));
        }
        ImGui::SameLine();
        if (ImGui::Button("Pick Target Skeleton...")) {
            const auto dir = !m_SkeletonPath.empty() ? m_SkeletonPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Skeleton Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetTargetSkeleton(PathFromUtf8(picked));
        }

        ImGui::Separator();
        ImGui::TextDisabled("Source Clip:");
        ImGui::SameLine();
        const std::string clipLabel = m_SourceClipPath.empty() ? "<Select Clip>" : PathToUtf8(m_SourceClipPath.filename());
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::BeginCombo("##RetargetSrcClipCombo", clipLabel.c_str())) {
            for (const auto& candidate : m_CompatibleSourceClipPaths) {
                const bool selected = PathsReferToSameFile(candidate, m_SourceClipPath);
                if (ImGui::Selectable(PathToUtf8(candidate.filename()).c_str(), selected)) {
                    SetRetargetSourceClip(candidate);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Browse Clip...")) {
            const auto dir = !m_SourceClipPath.empty() ? m_SourceClipPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Clip Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetSourceClip(PathFromUtf8(picked));
        }

        ImGui::Separator();
        ImGui::TextDisabled("Target Clip Bake & Atomic Rebake:");
        ImGui::InputText("Clip Name##RetargetBakeName", m_BakeOutputNameBuf, sizeof(m_BakeOutputNameBuf));
        ImGui::InputText("Output Path##RetargetBakeOut", m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf));
        if (ImGui::Button("Bake / Rebake Target Clip")) {
            if (m_BakeOutputPathBuf[0] != '\0') {
                BakeRetargetTargetClip(PathFromUtf8(m_BakeOutputPathBuf), m_BakeOutputNameBuf);
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(m_LastBakedClipPath.empty());
        if (ImGui::Button("Open Baked Clip")) {
            OpenBakedRetargetClipInClipMode();
        }
        ImGui::EndDisabled();
        if (!m_LastBakedClipPath.empty()) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Last Baked: %s", PathToUtf8(m_LastBakedClipPath.filename()).c_str());
        }
    }

    void AnimationStudioPanel::RenderRetargetMappingsTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        if (ImGui::Button("Auto-Map Joints")) {
            AutoMapRetargetBones();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu mappings)", def.JointMappings.size());

        if (m_SourceSkeleton && m_Skeleton &&
            !m_SourceSkeleton->GetBones().empty() && !m_Skeleton->GetBones().empty()) {
            const auto& srcBones = m_SourceSkeleton->GetBones();
            const auto& tgtBones = m_Skeleton->GetBones();
            m_NewMapSourceIdx = std::clamp(m_NewMapSourceIdx, 0, static_cast<int>(srcBones.size()) - 1);
            m_NewMapTargetIdx = std::clamp(m_NewMapTargetIdx, 0, static_cast<int>(tgtBones.size()) - 1);
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::BeginCombo("##NewMapSrc", srcBones[m_NewMapSourceIdx].Name.c_str())) {
                for (int i = 0; i < static_cast<int>(srcBones.size()); ++i) {
                    if (ImGui::Selectable(srcBones[i].Name.c_str(), i == m_NewMapSourceIdx)) m_NewMapSourceIdx = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::BeginCombo("##NewMapTgt", tgtBones[m_NewMapTargetIdx].Name.c_str())) {
                for (int i = 0; i < static_cast<int>(tgtBones.size()); ++i) {
                    if (ImGui::Selectable(tgtBones[i].Name.c_str(), i == m_NewMapTargetIdx)) m_NewMapTargetIdx = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Req##NewMapReq", &m_NewMapRequired);
            ImGui::SameLine();
            if (ImGui::SmallButton("+ Map")) {
                RetargetJointMapping m;
                m.MappingId = GenerateAnimationId();
                m.SourceBoneName = srcBones[m_NewMapSourceIdx].Name;
                m.TargetBoneName = tgtBones[m_NewMapTargetIdx].Name;
                m.ChainRole = InferRetargetChainRole(m.TargetBoneName);
                m.Required = m_NewMapRequired;
                AddRetargetMapping(m);
            }
        }

        ImGui::Separator();
        ImGui::BeginChild("##RetargetMappingList", ImVec2(0.0f, 0.0f), false);
        for (const auto& m : def.JointMappings) {
            ImGui::PushID(m.MappingId.c_str());
            const bool selected = (m_SelectedMappingId == m.MappingId);
            std::string row = m.SourceBoneName + " -> " + m.TargetBoneName + " [" + RetargetChainRoleLabel(m.ChainRole) + "]";
            if (ImGui::Selectable(row.c_str(), selected, 0, ImVec2(std::max(100.0f, ImGui::GetContentRegionAvail().x - 28.0f), 0.0f))) {
                m_SelectedMappingId = m.MappingId;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) {
                RemoveRetargetMapping(m.MappingId);
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRetargetAlignmentTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        int strictIdx = static_cast<int>(def.TransformStrictness);
        const char* strictItems[] = { "StrictRotationOnly", "PreserveTargetOffsets" };
        if (ImGui::Combo("Strictness", &strictIdx, strictItems, 2)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   static_cast<RetargetTransformStrictness>(strictIdx),
                                   def.RootTranslationPolicy, def.RootTranslationScale,
                                   def.SampleRate, def.UseExplicitReferencePoses);
        }

        int policyIdx = static_cast<int>(def.RootTranslationPolicy);
        const char* policyItems[] = { "InPlace", "TransferScaled", "TransferProportional" };
        if (ImGui::Combo("Root Policy", &policyIdx, policyItems, 3)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, static_cast<RetargetRootTranslationPolicy>(policyIdx),
                                   def.RootTranslationScale, def.SampleRate, def.UseExplicitReferencePoses);
        }

        float scale = def.RootTranslationScale;
        if (ImGui::DragFloat("Root Scale", &scale, 0.02f, 0.01f, 10.0f)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   std::max(0.01f, scale), def.SampleRate, def.UseExplicitReferencePoses);
        }

        int sampleRate = static_cast<int>(def.SampleRate);
        if (ImGui::DragInt("Sample Rate (Hz)", &sampleRate, 1.0f, 5, 120)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, static_cast<uint32_t>(std::max(5, sampleRate)), def.UseExplicitReferencePoses);
        }

        glm::vec3 basisEuler = glm::degrees(glm::eulerAngles(def.SourceToTargetBasisRotation));
        if (ImGui::DragFloat3("Basis Rot (deg)", &basisEuler.x, 1.0f, -180.0f, 180.0f)) {
            const glm::quat q = glm::normalize(glm::quat(glm::radians(basisEuler)));
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, q,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, def.SampleRate, def.UseExplicitReferencePoses);
        }

        bool explicitRef = def.UseExplicitReferencePoses;
        if (ImGui::Checkbox("Use Explicit Reference Poses", &explicitRef)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, def.SampleRate, explicitRef);
        }
        ImGui::TextDisabled("Ref Overrides: Src=%zu, Tgt=%zu",
                            def.SourceReferencePose.size(), def.TargetReferencePose.size());
        if (ImGui::SmallButton("Clear Src Ref")) ClearRetargetReferencePoseOverrides(true);
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear Tgt Ref")) ClearRetargetReferencePoseOverrides(false);
    }

    void AnimationStudioPanel::RenderRetargetDiagnosticsTab() {
        const auto& errs = m_RetargetDoc.GetLastBakeErrors();
        const auto& diags = m_RetargetDoc.GetLastBakeDiagnostics();
        const auto* ready = m_RetargetDoc.GetLastReadyBakedClip();
        if (ready) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Preview Ready: %s (%zu ch, %zu curves, %zu events)",
                               ready->Name.c_str(), ready->Channels.size(), ready->Curves.size(), ready->Events.size());
        } else {
            ImGui::TextDisabled("Preview not baked yet.");
        }
        ImGui::Separator();
        if (errs.empty()) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Validation Errors: 0");
        } else {
            for (const auto& e : errs) {
                ImGui::TextColored(EditorTheme::StopRed, "[Error] %s", e.c_str());
            }
        }
        for (const auto& d : diags) {
            ImGui::TextColored(EditorTheme::WarningAmber, "[Info] %s", d.c_str());
        }
    }

    void AnimationStudioPanel::RenderRetargetMode(float height) {
        ImGui::BeginChild("##AnimRetargetInspector", ImVec2(0.0f, height), true);
        struct TabDef { RetargetAuthoringTab Tab; const char* Label; };
        const TabDef tabs[] = {
            { RetargetAuthoringTab::Setup,       "Setup" },
            { RetargetAuthoringTab::Mappings,    "Mappings" },
            { RetargetAuthoringTab::Alignment,   "Alignment" },
            { RetargetAuthoringTab::Diagnostics, "Diag" }
        };
        for (size_t i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_RetargetTab == tabs[i].Tab);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
            if (ImGui::SmallButton((std::string(tabs[i].Label) + "##RetargetTab").c_str())) {
                m_RetargetTab = tabs[i].Tab;
            }
            if (active) ImGui::PopStyleColor();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reload##Retarget")) {
            ReloadRetargetDocument(false);
        }
        ImGui::Separator();

        switch (m_RetargetTab) {
            case RetargetAuthoringTab::Setup:       RenderRetargetSetupTab(); break;
            case RetargetAuthoringTab::Mappings:    RenderRetargetMappingsTab(); break;
            case RetargetAuthoringTab::Alignment:   RenderRetargetAlignmentTab(); break;
            case RetargetAuthoringTab::Diagnostics: RenderRetargetDiagnosticsTab(); break;
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderWorkspaceContents() {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
            if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveAllDocuments();
            } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveActiveDocument();
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Undo()) {
                    RepairClipKeySelection();
                    m_ClipPreviewRev = 0;
                    UpdateClipPreviewPose(m_PreviewTimeSeconds);
                } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Undo()) {
                    RefreshControllerAfterUndoRedo();
                } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Undo()) {
                    RefreshRetargetAfterUndoRedo();
                }
            } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)))) {
                if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Redo()) {
                    RepairClipKeySelection();
                    m_ClipPreviewRev = 0;
                    UpdateClipPreviewPose(m_PreviewTimeSeconds);
                } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Redo()) {
                    RefreshControllerAfterUndoRedo();
                } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Redo()) {
                    RefreshRetargetAfterUndoRedo();
                }
            } else if (m_Mode == AnimationStudioMode::Clip) {
                if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) {
                    CopySelectedKeys();
                } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V) && m_Clipboard.HasData()) {
                    const std::string target = !m_SelectedBoneName.empty() ? m_SelectedBoneName : m_ActiveCurveName;
                    PasteKeys(m_Clipboard.Kind, target, SnapTimeIfEnabled(m_PreviewTimeSeconds));
                } else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !m_SelectedKeys.empty()) {
                    DeleteSelectedKeys();
                }
            }
        }

        RenderToolbar();
        ImGui::Separator();

        const float availW = ImGui::GetContentRegionAvail().x;
        const float availH = std::max(120.0f, ImGui::GetContentRegionAvail().y);
        const float previewW = std::clamp(availW * 0.56f, 260.0f, std::max(260.0f, availW - 220.0f));

        if (m_Mode == AnimationStudioMode::Clip && availH >= 320.0f) {
            const float bottomH = std::clamp(availH * 0.42f, 170.0f, 340.0f);
            const float topH = std::max(110.0f, availH - bottomH - 6.0f);

            RenderSharedPreviewPane(previewW, topH);
            ImGui::SameLine();
            RenderClipMode(topH);

            ImGui::BeginChild("##AnimClipTimelineContainer", ImVec2(0.0f, bottomH), true);
            {
                const int sub = static_cast<int>(m_ClipSubView);
                if (ImGui::SmallButton(sub == 0 ? "[Split]" : "Split")) m_ClipSubView = ClipEditorSubView::Split;
                ImGui::SameLine();
                if (ImGui::SmallButton(sub == 1 ? "[Dope Sheet]" : "Dope Sheet")) m_ClipSubView = ClipEditorSubView::DopeSheet;
                ImGui::SameLine();
                if (ImGui::SmallButton(sub == 2 ? "[Float Curves]" : "Float Curves")) m_ClipSubView = ClipEditorSubView::FloatCurves;
                ImGui::SameLine();
                ImGui::Checkbox("Snap##DopeSnap", &m_TimelineSnap);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(80.0f);
                ImGui::SliderFloat("Zoom##DopeZoom", &m_TimelineZoom, 0.5f, 6.0f, "%.1fx");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Event##Bar")) {
                    AnimationEventDefinition ev;
                    ev.Id = GenerateAnimationId();
                    ev.Name = m_NewEventNameBuf[0] ? m_NewEventNameBuf : "Event";
                    ev.Time = SnapTimeIfEnabled(m_PreviewTimeSeconds);
                    InsertEvent(ev);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("+ SyncMarker##Bar")) {
                    SyncMarkerDefinition mk;
                    mk.Id = GenerateAnimationId();
                    mk.Name = m_NewMarkerNameBuf[0] ? m_NewMarkerNameBuf : "Sync";
                    mk.Time = SnapTimeIfEnabled(m_PreviewTimeSeconds);
                    InsertSyncMarker(mk);
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(m_SelectedKeys.empty());
                if (ImGui::SmallButton("Copy")) CopySelectedKeys();
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(!m_Clipboard.HasData());
                if (ImGui::SmallButton("Paste")) {
                    const std::string target = (m_Clipboard.Kind == ClipTrackKind::FloatCurve)
                        ? m_ActiveCurveName
                        : (!m_SelectedKeys.empty() ? m_SelectedKeys.front().TrackName : m_SelectedBoneName);
                    PasteKeys(m_Clipboard.Kind, target, SnapTimeIfEnabled(m_PreviewTimeSeconds));
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(m_SelectedKeys.empty());
                if (ImGui::SmallButton("Delete")) DeleteSelectedKeys();
                ImGui::EndDisabled();

                const float areaH = std::max(80.0f, ImGui::GetContentRegionAvail().y);
                const float areaW = ImGui::GetContentRegionAvail().x;
                if (m_ClipSubView == ClipEditorSubView::Split && areaW >= 420.0f) {
                    RenderClipDopeSheet(areaW * 0.57f, areaH);
                    ImGui::SameLine();
                    RenderClipFloatCurveEditor(areaH);
                } else if (m_ClipSubView == ClipEditorSubView::FloatCurves) {
                    RenderClipFloatCurveEditor(areaH);
                } else {
                    RenderClipDopeSheet(0.0f, areaH);
                }
            }
            ImGui::EndChild();
        } else if (m_Mode == AnimationStudioMode::Controller && availW >= 820.0f && availH >= 320.0f) {
            const float leftW = std::clamp(availW * 0.30f, 240.0f, 420.0f);
            const float rightW = std::clamp(availW * 0.32f, 260.0f, 420.0f);
            const float centerW = std::max(240.0f, availW - leftW - rightW - 12.0f);
            const float previewH = std::clamp(availH * 0.58f, 160.0f, availH - 120.0f);
            const float telH = std::max(80.0f, availH - previewH - 6.0f);

            ImGui::BeginGroup();
            RenderSharedPreviewPane(leftW, previewH);
            ImGui::BeginChild("##AnimControllerTelemetryLeft", ImVec2(leftW, telH), true);
            RenderControllerTelemetrySection();
            ImGui::EndChild();
            ImGui::EndGroup();

            ImGui::SameLine();
            RenderControllerFSMGraphPane(centerW, availH);
            ImGui::SameLine();
            RenderControllerAuthoringPane(availH);
        } else if (m_Mode == AnimationStudioMode::Retarget && availW >= 820.0f && availH >= 280.0f) {
            const float dualW = std::clamp(availW * 0.33f, 240.0f, 460.0f);
            RenderSourcePreviewPane(dualW, availH);
            ImGui::SameLine();
            RenderSharedPreviewPane(dualW, availH);
            ImGui::SameLine();
            RenderRetargetMode(availH);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            const float topH = std::max(140.0f, availH * 0.50f);
            const float halfW = std::max(140.0f, (availW - 8.0f) * 0.5f);
            RenderSourcePreviewPane(halfW, topH);
            ImGui::SameLine();
            RenderSharedPreviewPane(halfW, topH);
            RenderRetargetMode(std::max(100.0f, availH - topH - 6.0f));
        } else {
            RenderSharedPreviewPane(previewW, availH);
            ImGui::SameLine();

            switch (m_Mode) {
                case AnimationStudioMode::Rig:        RenderRigMode(availH); break;
                case AnimationStudioMode::Clip:       RenderClipMode(availH); break;
                case AnimationStudioMode::Controller: RenderControllerMode(availH); break;
                case AnimationStudioMode::Retarget:   RenderRetargetMode(availH); break;
            }
        }
    }

    void AnimationStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) {
            m_IsOpen = false;
            return;
        }
        m_IsOpen = true;

        std::string title = "Animation Studio - " + GetWorkspaceTitle();
        if (IsDirty()) title += "*";
        title += "###AnimationStudio";

        ImGui::SetNextWindowSize(ImVec2(1280.0f, 760.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title.c_str(), p_open)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
    }

    void AnimationStudioPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID) {
        m_IsOpen = true;

        std::string title = "##AnimationStudioWorkspace";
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
