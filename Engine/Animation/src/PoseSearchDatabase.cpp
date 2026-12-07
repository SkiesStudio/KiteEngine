#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace Kite {
namespace {

    constexpr uint32_t kKDLeafSize = 16u;
    constexpr float kContinuingTimeTolerance = 0.06f;

    bool IsFiniteF(float v) noexcept { return std::isfinite(v); }

    bool IsFiniteV2(const glm::vec2& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y);
    }

    bool IsFiniteV3(const glm::vec3& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool ValidateQueryFinite(const PoseSearchQuery& q) noexcept {
        for (size_t i = 0; i < 3; ++i) {
            if (!IsFiniteV2(q.TrajectoryPosXZ[i]) || !IsFiniteV2(q.TrajectoryFacingXZ[i])) {
                return false;
            }
        }
        return IsFiniteV3(q.LeftFootPos) && IsFiniteV3(q.RightFootPos) &&
               IsFiniteV3(q.LeftFootVel) && IsFiniteV3(q.RightFootVel) &&
               IsFiniteV3(q.PelvisVel);
    }

    int ResolveBoneByPreferredName(const Skeleton& rig, const std::string& preferred, std::initializer_list<const char*> fallbacks) {
        if (!preferred.empty()) {
            const int idx = rig.FindBoneIndex(preferred);
            if (idx >= 0) return idx;
        }
        for (const char* name : fallbacks) {
            const int idx = rig.FindBoneIndex(name);
            if (idx >= 0) return idx;
        }
        return -1;
    }

    glm::vec2 ForwardXZFromMatrix(const glm::mat4& m) {
        const glm::vec3 fwd = glm::vec3(m[2]); // +Z axis in Kite convention
        glm::vec2 h(fwd.x, fwd.z);
        const float lenSq = glm::dot(h, h);
        if (lenSq < 1e-8f) return glm::vec2(0.0f, 1.0f);
        return h / std::sqrt(lenSq);
    }

    glm::vec2 RotateXZIntoFrame(const glm::vec2& worldVec, const glm::vec2& frameFwd) {
        // Express worldVec in frame where frameFwd maps to +Z(0,1) and right = (frameFwd.y, -frameFwd.x)
        const glm::vec2 right(frameFwd.y, -frameFwd.x);
        return glm::vec2(glm::dot(worldVec, right), glm::dot(worldVec, frameFwd));
    }

    glm::vec3 RotateVec3ByFrameYaw(const glm::vec3& worldVec, const glm::vec2& frameFwd) {
        const glm::vec2 rotatedXZ = RotateXZIntoFrame(glm::vec2(worldVec.x, worldVec.z), frameFwd);
        return glm::vec3(rotatedXZ.x, worldVec.y, rotatedXZ.y);
    }

    struct BinaryWriteHelper {
        std::vector<uint8_t> Bytes;
        void U32(uint32_t v) {
            const size_t off = Bytes.size();
            Bytes.resize(off + 4u);
            std::memcpy(Bytes.data() + off, &v, 4u);
        }
        void I32(int32_t v) {
            const size_t off = Bytes.size();
            Bytes.resize(off + 4u);
            std::memcpy(Bytes.data() + off, &v, 4u);
        }
        void F32(float v) {
            const size_t off = Bytes.size();
            Bytes.resize(off + 4u);
            std::memcpy(Bytes.data() + off, &v, 4u);
        }
        void Str(const std::string& s) {
            U32(static_cast<uint32_t>(s.size()));
            if (!s.empty()) {
                const size_t off = Bytes.size();
                Bytes.resize(off + s.size());
                std::memcpy(Bytes.data() + off, s.data(), s.size());
            }
        }
    };

    struct BinaryReadHelper {
        std::span<const uint8_t> Data;
        size_t Pos = 0;
        bool Good = true;

        uint32_t U32() {
            if (!Good || Pos + 4u > Data.size()) { Good = false; return 0u; }
            uint32_t v = 0u;
            std::memcpy(&v, Data.data() + Pos, 4u);
            Pos += 4u;
            return v;
        }
        int32_t I32() {
            if (!Good || Pos + 4u > Data.size()) { Good = false; return -1; }
            int32_t v = -1;
            std::memcpy(&v, Data.data() + Pos, 4u);
            Pos += 4u;
            return v;
        }
        float F32() {
            if (!Good || Pos + 4u > Data.size()) { Good = false; return 0.0f; }
            float v = 0.0f;
            std::memcpy(&v, Data.data() + Pos, 4u);
            Pos += 4u;
            return v;
        }
        std::string Str() {
            const uint32_t len = U32();
            if (!Good || len > 1024u * 1024u || Pos + len > Data.size()) { Good = false; return {}; }
            std::string s(reinterpret_cast<const char*>(Data.data() + Pos), len);
            Pos += len;
            return s;
        }
    };

} // namespace

    bool PoseSearchDatabaseDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto err = [&](const std::string& msg) {
            valid = false;
            if (outErrors) outErrors->push_back("PoseSearchDatabase '" + Name + "': " + msg);
        };
        if (SchemaVersion != 1u) err("Unsupported SchemaVersion");
        if (Id.empty()) err("Id cannot be empty");
        if (Name.empty()) err("Name cannot be empty");
        if (SkeletonRef.empty()) err("SkeletonRef cannot be empty");
        if (!IsFiniteF(SampleRate) || SampleRate <= 0.0f || SampleRate > 240.0f) err("SampleRate must be in (0, 240]");
        if (!IsFiniteF(TrajectoryWeight) || TrajectoryWeight < 0.0f) err("TrajectoryWeight must be finite >= 0");
        if (!IsFiniteF(PoseWeight) || PoseWeight < 0.0f) err("PoseWeight must be finite >= 0");
        if (!IsFiniteF(VelocityWeight) || VelocityWeight < 0.0f) err("VelocityWeight must be finite >= 0");
        if (!IsFiniteF(ContinuingPoseBias)) err("ContinuingPoseBias must be finite");
        if (!IsFiniteF(InertializeDuration) || InertializeDuration < 0.0f) err("InertializeDuration must be finite >= 0");
        if (ClipRefs.empty()) err("ClipRefs must contain at least one clip reference");
        for (size_t i = 0; i < ClipRefs.size(); ++i) {
            if (ClipRefs[i].empty()) err("ClipRefs[" + std::to_string(i) + "] cannot be empty");
        }
        return valid;
    }

    PoseSearchDatabase::~PoseSearchDatabase() {
        ReleaseTelemetryAccounting();
    }

    PoseSearchDatabase::PoseSearchDatabase(const PoseSearchDatabase& other)
        : m_Name(other.m_Name),
          m_CompatibilitySignature(other.m_CompatibilitySignature),
          m_ClipRefs(other.m_ClipRefs),
          m_SampleRate(other.m_SampleRate),
          m_TrajectoryWeight(other.m_TrajectoryWeight),
          m_PoseWeight(other.m_PoseWeight),
          m_VelocityWeight(other.m_VelocityWeight),
          m_ContinuingPoseBias(other.m_ContinuingPoseBias),
          m_InertializeDuration(other.m_InertializeDuration),
          m_FeatureMeans(other.m_FeatureMeans),
          m_FeatureInvStdWeight(other.m_FeatureInvStdWeight),
          m_Entries(other.m_Entries),
          m_NormalizedFeatures(other.m_NormalizedFeatures),
          m_KDNodes(other.m_KDNodes),
          m_TrackedTelemetryBytes(0) {
        UpdateTelemetryAccounting();
    }

    PoseSearchDatabase& PoseSearchDatabase::operator=(const PoseSearchDatabase& other) {
        if (this == &other) return *this;
        ReleaseTelemetryAccounting();
        m_Name = other.m_Name;
        m_CompatibilitySignature = other.m_CompatibilitySignature;
        m_ClipRefs = other.m_ClipRefs;
        m_SampleRate = other.m_SampleRate;
        m_TrajectoryWeight = other.m_TrajectoryWeight;
        m_PoseWeight = other.m_PoseWeight;
        m_VelocityWeight = other.m_VelocityWeight;
        m_ContinuingPoseBias = other.m_ContinuingPoseBias;
        m_InertializeDuration = other.m_InertializeDuration;
        m_FeatureMeans = other.m_FeatureMeans;
        m_FeatureInvStdWeight = other.m_FeatureInvStdWeight;
        m_Entries = other.m_Entries;
        m_NormalizedFeatures = other.m_NormalizedFeatures;
        m_KDNodes = other.m_KDNodes;
        UpdateTelemetryAccounting();
        return *this;
    }

    PoseSearchDatabase::PoseSearchDatabase(PoseSearchDatabase&& other) noexcept
        : m_Name(std::move(other.m_Name)),
          m_CompatibilitySignature(std::move(other.m_CompatibilitySignature)),
          m_ClipRefs(std::move(other.m_ClipRefs)),
          m_SampleRate(other.m_SampleRate),
          m_TrajectoryWeight(other.m_TrajectoryWeight),
          m_PoseWeight(other.m_PoseWeight),
          m_VelocityWeight(other.m_VelocityWeight),
          m_ContinuingPoseBias(other.m_ContinuingPoseBias),
          m_InertializeDuration(other.m_InertializeDuration),
          m_FeatureMeans(other.m_FeatureMeans),
          m_FeatureInvStdWeight(other.m_FeatureInvStdWeight),
          m_Entries(std::move(other.m_Entries)),
          m_NormalizedFeatures(std::move(other.m_NormalizedFeatures)),
          m_KDNodes(std::move(other.m_KDNodes)),
          m_TrackedTelemetryBytes(other.m_TrackedTelemetryBytes) {
        other.m_TrackedTelemetryBytes = 0;
    }

    PoseSearchDatabase& PoseSearchDatabase::operator=(PoseSearchDatabase&& other) noexcept {
        if (this == &other) return *this;
        ReleaseTelemetryAccounting();
        m_Name = std::move(other.m_Name);
        m_CompatibilitySignature = std::move(other.m_CompatibilitySignature);
        m_ClipRefs = std::move(other.m_ClipRefs);
        m_SampleRate = other.m_SampleRate;
        m_TrajectoryWeight = other.m_TrajectoryWeight;
        m_PoseWeight = other.m_PoseWeight;
        m_VelocityWeight = other.m_VelocityWeight;
        m_ContinuingPoseBias = other.m_ContinuingPoseBias;
        m_InertializeDuration = other.m_InertializeDuration;
        m_FeatureMeans = other.m_FeatureMeans;
        m_FeatureInvStdWeight = other.m_FeatureInvStdWeight;
        m_Entries = std::move(other.m_Entries);
        m_NormalizedFeatures = std::move(other.m_NormalizedFeatures);
        m_KDNodes = std::move(other.m_KDNodes);
        m_TrackedTelemetryBytes = other.m_TrackedTelemetryBytes;
        other.m_TrackedTelemetryBytes = 0;
        return *this;
    }

    uint64_t PoseSearchDatabase::ComputeResidentByteSize() const noexcept {
        uint64_t bytes = sizeof(PoseSearchDatabase);
        bytes += static_cast<uint64_t>(m_Entries.capacity()) * sizeof(PoseSearchEntry);
        bytes += static_cast<uint64_t>(m_NormalizedFeatures.capacity()) * sizeof(float);
        bytes += static_cast<uint64_t>(m_KDNodes.capacity()) * sizeof(PoseSearchKDNode);
        for (const auto& s : m_ClipRefs) {
            bytes += static_cast<uint64_t>(s.capacity());
        }
        return bytes;
    }

    void PoseSearchDatabase::UpdateTelemetryAccounting() noexcept {
        const uint64_t newBytes = ComputeResidentByteSize();
        if (newBytes == m_TrackedTelemetryBytes) return;
        auto& reg = MemoryTelemetryRegistry::Get();
        if (m_TrackedTelemetryBytes > 0) {
            reg.RecordFree(MemoryDomain::PoseSearchDatabase, m_TrackedTelemetryBytes);
        }
        if (newBytes > 0) {
            reg.RecordAlloc(MemoryDomain::PoseSearchDatabase, newBytes);
        }
        m_TrackedTelemetryBytes = newBytes;
    }

    void PoseSearchDatabase::ReleaseTelemetryAccounting() noexcept {
        if (m_TrackedTelemetryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::PoseSearchDatabase, m_TrackedTelemetryBytes);
            m_TrackedTelemetryBytes = 0;
        }
    }

    bool PoseSearchDatabase::BuildFromClips(
        const PoseSearchDatabaseDefinition& def,
        const Skeleton& rig,
        const std::vector<std::shared_ptr<const AnimationClip>>& clips,
        std::shared_ptr<PoseSearchDatabase>& outDb,
        std::string* outError) {
        if (outError) outError->clear();
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            return false;
        };

        std::vector<std::string> valErrs;
        if (!def.Validate(&valErrs)) {
            return fail(valErrs.empty() ? "Invalid PoseSearchDatabaseDefinition" : valErrs.front());
        }
        if (!rig.IsValid() || rig.GetBoneCount() == 0) {
            return fail("PoseSearchDatabase requires a valid non-empty skeleton");
        }
        if (clips.size() != def.ClipRefs.size()) {
            return fail("Resolved clip vector count does not match ClipRefs count");
        }

        const std::string rigSig = SkeletonDefinition::ComputeSignature(rig.GetBones());
        if (!def.CompatibilitySignature.empty() && def.CompatibilitySignature != rigSig) {
            return fail("PoseSearchDatabase rig CompatibilitySignature mismatch");
        }

        std::vector<size_t> evalOrder;
        if (!rig.BuildEvaluationOrder(evalOrder)) {
            return fail("Failed building evaluation order for skeleton");
        }

        const size_t boneCount = rig.GetBoneCount();
        std::vector<BoneTransform> bindPose(boneCount);
        for (size_t i = 0; i < boneCount; ++i) {
            if (!rig.GetBones()[i].GetBindTransform(bindPose[i])) {
                bindPose[i] = BoneTransform::FromMatrix(rig.GetBones()[i].LocalTransform);
            }
        }

        const int pelvisIdx = std::max(0, ResolveBoneByPreferredName(rig, def.PelvisBoneName, { "Hips", "Pelvis", "hips", "pelvis", "Root" }));
        const int leftFootIdx = ResolveBoneByPreferredName(rig, def.LeftFootBoneName, { "LeftFoot", "Foot_L", "L_Foot", "foot_l" });
        const int rightFootIdx = ResolveBoneByPreferredName(rig, def.RightFootBoneName, { "RightFoot", "Foot_R", "R_Foot", "foot_r" });
        const int rootIdx = (rig.GetRootBoneIndex() >= 0) ? rig.GetRootBoneIndex() : 0;

        auto db = std::make_shared<PoseSearchDatabase>();
        db->m_Name = def.Name;
        db->m_CompatibilitySignature = rigSig;
        db->m_ClipRefs = def.ClipRefs;
        db->m_SampleRate = def.SampleRate;
        db->m_TrajectoryWeight = def.TrajectoryWeight;
        db->m_PoseWeight = def.PoseWeight;
        db->m_VelocityWeight = def.VelocityWeight;
        db->m_ContinuingPoseBias = def.ContinuingPoseBias;
        db->m_InertializeDuration = def.InertializeDuration;

        std::vector<RawSample> rawSamples;
        AnimationPose poseA(boneCount), posePrev(boneCount), poseNext(boneCount), poseZero(boneCount), poseEnd(boneCount), poseFut(boneCount);
        std::vector<glm::mat4> globA(boneCount), globPrev(boneCount), globNext(boneCount), globZero(boneCount), globEnd(boneCount), globFut(boneCount);

        const float dtVel = 1.0f / std::max(10.0f, def.SampleRate);
        const float step = 1.0f / std::max(1.0f, def.SampleRate);

        for (size_t cIdx = 0; cIdx < clips.size(); ++cIdx) {
            const auto& clip = clips[cIdx];
            if (!clip) {
                return fail("Null clip at index " + std::to_string(cIdx));
            }
            if (!clip->Validate(&rig, &valErrs)) {
                return fail(valErrs.empty() ? ("Clip invalid against rig at index " + std::to_string(cIdx)) : valErrs.front());
            }

            std::vector<int> boneToChannel;
            clip->BuildBoneChannelMap(rig, boneToChannel);

            const auto& rm = clip->GetRootMotion();
            int locoIdx = rootIdx;
            if (rm.Mode == RootMotionMode::LocomotionBone && !rm.LocomotionBone.empty()) {
                const int found = rig.FindBoneIndex(rm.LocomotionBone);
                if (found >= 0) locoIdx = found;
            } else if (rm.Mode == RootMotionMode::None) {
                // Fall back to pelvis only if root bone has no horizontal motion
                locoIdx = rootIdx;
            }

            const float duration = std::max(0.0f, clip->GetDuration());
            const uint32_t sampleCount = (duration > 1e-4f)
                ? std::max(1u, static_cast<uint32_t>(std::floor(duration / step + 0.5f)))
                : 1u;

            // Evaluate root/locomotion span across full clip for loop-aware trajectory extrapolation.
            auto sampleGlobalsAt = [&](float t, AnimationPose& tmpPose, std::vector<glm::mat4>& outGlob, bool loopClip) {
                clip->SamplePosePrebound(t, rig, boneToChannel, bindPose, tmpPose, loopClip, nullptr);
                tmpPose.ComputeGlobalMatricesWithOrder(rig, evalOrder, outGlob);
            };
            sampleGlobalsAt(0.0f, poseZero, globZero, true);
            sampleGlobalsAt(duration, poseEnd, globEnd, false);
            const glm::vec3 clipRootDelta = glm::vec3(globEnd[static_cast<size_t>(locoIdx)][3]) -
                                            glm::vec3(globZero[static_cast<size_t>(locoIdx)][3]);

            auto evalWorldTrajectoryAt = [&](float targetT, glm::vec3& outPos, glm::vec2& outFwdXZ) {
                if (duration <= 1e-4f) {
                    outPos = glm::vec3(globZero[static_cast<size_t>(locoIdx)][3]);
                    outFwdXZ = ForwardXZFromMatrix(globZero[static_cast<size_t>(locoIdx)]);
                    return;
                }
                const float wraps = std::floor(targetT / duration);
                const float modT = targetT - wraps * duration;
                sampleGlobalsAt(modT, poseFut, globFut, true);
                outPos = glm::vec3(globFut[static_cast<size_t>(locoIdx)][3]) + clipRootDelta * wraps;
                outFwdXZ = ForwardXZFromMatrix(globFut[static_cast<size_t>(locoIdx)]);
            };

            for (uint32_t s = 0; s < sampleCount; ++s) {
                const float t = (sampleCount > 1u)
                    ? std::min(duration, static_cast<float>(s) * step)
                    : 0.0f;

                sampleGlobalsAt(t, poseA, globA, true);
                const float tPrev = (duration > 1e-4f) ? (t - dtVel) : 0.0f;
                const float tNext = (duration > 1e-4f) ? (t + dtVel) : 0.0f;
                sampleGlobalsAt(tPrev, posePrev, globPrev, true);
                sampleGlobalsAt(tNext, poseNext, globNext, true);

                const glm::mat4& locoMat = globA[static_cast<size_t>(locoIdx)];
                const glm::vec3 basePos = glm::vec3(locoMat[3]);
                const glm::vec2 baseFwd = ForwardXZFromMatrix(locoMat);

                RawSample sample;
                sample.Entry.ClipIndex = static_cast<uint32_t>(cIdx);
                sample.Entry.SampleTime = t;
                sample.Entry.ClipDuration = duration;

                // Trajectory 0.3s / 0.6s / 1.0s
                for (size_t h = 0; h < 3; ++h) {
                    glm::vec3 futPos(0.0f);
                    glm::vec2 futFwd(0.0f, 1.0f);
                    evalWorldTrajectoryAt(t + kPoseTrajectoryHorizons[h], futPos, futFwd);
                    const glm::vec2 localDelta = RotateXZIntoFrame(glm::vec2(futPos.x - basePos.x, futPos.z - basePos.z), baseFwd);
                    const glm::vec2 localFwd = RotateXZIntoFrame(futFwd, baseFwd);
                    sample.Features[h * 2 + 0] = localDelta.x;
                    sample.Features[h * 2 + 1] = localDelta.y;
                    sample.Features[6 + h * 2 + 0] = localFwd.x;
                    sample.Features[6 + h * 2 + 1] = localFwd.y;
                }

                // Foot local positions & velocities relative to character ground frame
                auto getJointWorldPos = [&](const std::vector<glm::mat4>& g, int idx) -> glm::vec3 {
                    return (idx >= 0 && static_cast<size_t>(idx) < g.size())
                        ? glm::vec3(g[static_cast<size_t>(idx)][3])
                        : basePos;
                };
                const glm::vec3 lfCur = getJointWorldPos(globA, leftFootIdx);
                const glm::vec3 rfCur = getJointWorldPos(globA, rightFootIdx);
                const glm::vec3 pelCur = getJointWorldPos(globA, pelvisIdx);

                const glm::vec3 lfLocal = RotateVec3ByFrameYaw(lfCur - basePos, baseFwd);
                const glm::vec3 rfLocal = RotateVec3ByFrameYaw(rfCur - basePos, baseFwd);

                const float denom = std::max(1e-4f, (duration > 1e-4f) ? (2.0f * dtVel) : 1.0f);
                const glm::vec3 lfVel = RotateVec3ByFrameYaw((getJointWorldPos(globNext, leftFootIdx) - getJointWorldPos(globPrev, leftFootIdx)) / denom, baseFwd);
                const glm::vec3 rfVel = RotateVec3ByFrameYaw((getJointWorldPos(globNext, rightFootIdx) - getJointWorldPos(globPrev, rightFootIdx)) / denom, baseFwd);
                const glm::vec3 pelVel = RotateVec3ByFrameYaw((getJointWorldPos(globNext, pelvisIdx) - getJointWorldPos(globPrev, pelvisIdx)) / denom, baseFwd);

                sample.Features[12] = lfLocal.x; sample.Features[13] = lfLocal.y; sample.Features[14] = lfLocal.z;
                sample.Features[15] = rfLocal.x; sample.Features[16] = rfLocal.y; sample.Features[17] = rfLocal.z;
                sample.Features[18] = lfVel.x;   sample.Features[19] = lfVel.y;   sample.Features[20] = lfVel.z;
                sample.Features[21] = rfVel.x;   sample.Features[22] = rfVel.y;   sample.Features[23] = rfVel.z;
                sample.Features[24] = pelVel.x;  sample.Features[25] = pelVel.y;  sample.Features[26] = pelVel.z;

                rawSamples.push_back(sample);
            }
        }

        if (rawSamples.empty()) {
            return fail("PoseSearchDatabase produced 0 pose samples");
        }

        const size_t n = rawSamples.size();
        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) {
            double sum = 0.0;
            for (size_t i = 0; i < n; ++i) sum += static_cast<double>(rawSamples[i].Features[d]);
            const double mean = sum / static_cast<double>(n);
            double var = 0.0;
            for (size_t i = 0; i < n; ++i) {
                const double diff = static_cast<double>(rawSamples[i].Features[d]) - mean;
                var += diff * diff;
            }
            const float stdDev = std::max(1e-3f, static_cast<float>(std::sqrt(var / static_cast<double>(n))));
            float w = 1.0f;
            if (d < 12u) w = def.TrajectoryWeight;
            else if (d < 18u) w = def.PoseWeight;
            else w = def.VelocityWeight;

            db->m_FeatureMeans[d] = static_cast<float>(mean);
            db->m_FeatureInvStdWeight[d] = w / stdDev;
        }

        db->m_Entries.resize(n);
        db->m_NormalizedFeatures.resize(n * kPoseFeatureDim);
        for (size_t i = 0; i < n; ++i) {
            db->m_Entries[i] = rawSamples[i].Entry;
            float* dst = db->m_NormalizedFeatures.data() + i * kPoseFeatureDim;
            for (uint32_t d = 0; d < kPoseFeatureDim; ++d) {
                dst[d] = (rawSamples[i].Features[d] - db->m_FeatureMeans[d]) * db->m_FeatureInvStdWeight[d];
            }
        }

        db->m_KDNodes.reserve(std::max<size_t>(1u, (n * 2u) / kKDLeafSize + 4u));
        db->m_KDNodes.emplace_back();
        db->BuildKDTreeRecursive(0, 0u, static_cast<uint32_t>(n));
        db->UpdateTelemetryAccounting();

        outDb = std::move(db);
        return true;
    }

    void PoseSearchDatabase::BuildKDTreeRecursive(int32_t nodeIdx, uint32_t first, uint32_t count) {
        if (count <= kKDLeafSize) {
            m_KDNodes[static_cast<size_t>(nodeIdx)] = PoseSearchKDNode{ 0u, 0.0f, -1, -1, first, count };
            return;
        }

        // Choose split dimension with largest spread across [first, first + count).
        uint32_t bestDim = 0u;
        float bestSpan = -1.0f;
        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) {
            float lo = std::numeric_limits<float>::max();
            float hi = -std::numeric_limits<float>::max();
            for (uint32_t i = 0; i < count; ++i) {
                const float v = m_NormalizedFeatures[static_cast<size_t>(first + i) * kPoseFeatureDim + d];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            const float span = hi - lo;
            if (span > bestSpan) {
                bestSpan = span;
                bestDim = d;
            }
        }

        if (bestSpan <= 1e-6f) {
            m_KDNodes[static_cast<size_t>(nodeIdx)] = PoseSearchKDNode{ 0u, 0.0f, -1, -1, first, count };
            return;
        }

        // Partition entries & normalized features around median index along bestDim.
        std::vector<uint32_t> perm(count);
        std::iota(perm.begin(), perm.end(), 0u);
        const uint32_t mid = count / 2u;
        std::nth_element(perm.begin(), perm.begin() + mid, perm.end(), [&](uint32_t a, uint32_t b) {
            const float va = m_NormalizedFeatures[static_cast<size_t>(first + a) * kPoseFeatureDim + bestDim];
            const float vb = m_NormalizedFeatures[static_cast<size_t>(first + b) * kPoseFeatureDim + bestDim];
            return va < vb;
        });

        std::vector<PoseSearchEntry> tmpEntries(count);
        std::vector<float> tmpFeatures(static_cast<size_t>(count) * kPoseFeatureDim);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t src = first + perm[i];
            tmpEntries[i] = m_Entries[src];
            std::memcpy(tmpFeatures.data() + static_cast<size_t>(i) * kPoseFeatureDim,
                        m_NormalizedFeatures.data() + static_cast<size_t>(src) * kPoseFeatureDim,
                        kPoseFeatureDim * sizeof(float));
        }
        std::memcpy(m_Entries.data() + first, tmpEntries.data(), count * sizeof(PoseSearchEntry));
        std::memcpy(m_NormalizedFeatures.data() + static_cast<size_t>(first) * kPoseFeatureDim,
                    tmpFeatures.data(), static_cast<size_t>(count) * kPoseFeatureDim * sizeof(float));

        const float splitVal = m_NormalizedFeatures[static_cast<size_t>(first + mid) * kPoseFeatureDim + bestDim];
        const int32_t leftIdx = static_cast<int32_t>(m_KDNodes.size());
        m_KDNodes.emplace_back();
        const int32_t rightIdx = static_cast<int32_t>(m_KDNodes.size());
        m_KDNodes.emplace_back();

        m_KDNodes[static_cast<size_t>(nodeIdx)].SplitDim = bestDim;
        m_KDNodes[static_cast<size_t>(nodeIdx)].SplitValue = splitVal;
        m_KDNodes[static_cast<size_t>(nodeIdx)].LeftChild = leftIdx;
        m_KDNodes[static_cast<size_t>(nodeIdx)].RightChild = rightIdx;
        m_KDNodes[static_cast<size_t>(nodeIdx)].FirstEntry = first;
        m_KDNodes[static_cast<size_t>(nodeIdx)].EntryCount = count;

        BuildKDTreeRecursive(leftIdx, first, mid);
        BuildKDTreeRecursive(rightIdx, first + mid, count - mid);
    }

    void PoseSearchDatabase::NormalizeQuery(const PoseSearchQuery& query,
                                            std::array<float, kPoseFeatureDim>& outVec) const noexcept {
        std::array<float, kPoseFeatureDim> raw{};
        for (size_t h = 0; h < 3; ++h) {
            raw[h * 2 + 0] = query.TrajectoryPosXZ[h].x;
            raw[h * 2 + 1] = query.TrajectoryPosXZ[h].y;
            raw[6 + h * 2 + 0] = query.TrajectoryFacingXZ[h].x;
            raw[6 + h * 2 + 1] = query.TrajectoryFacingXZ[h].y;
        }
        raw[12] = query.LeftFootPos.x;  raw[13] = query.LeftFootPos.y;  raw[14] = query.LeftFootPos.z;
        raw[15] = query.RightFootPos.x; raw[16] = query.RightFootPos.y; raw[17] = query.RightFootPos.z;
        raw[18] = query.LeftFootVel.x;  raw[19] = query.LeftFootVel.y;  raw[20] = query.LeftFootVel.z;
        raw[21] = query.RightFootVel.x; raw[22] = query.RightFootVel.y; raw[23] = query.RightFootVel.z;
        raw[24] = query.PelvisVel.x;    raw[25] = query.PelvisVel.y;    raw[26] = query.PelvisVel.z;

        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) {
            outVec[d] = (raw[d] - m_FeatureMeans[d]) * m_FeatureInvStdWeight[d];
        }
    }

    PoseSearchResult PoseSearchDatabase::Query(const PoseSearchQuery& query,
                                               uint32_t currentClipIndex,
                                               float currentTime) const noexcept {
        PoseSearchResult best{};
        if (IsEmpty() || !ValidateQueryFinite(query) || !IsFiniteF(currentTime)) {
            return best;
        }

        std::array<float, kPoseFeatureDim> qNorm{};
        NormalizeQuery(query, qNorm);
        const uint32_t evalDims = query.UsePoseFeatures ? kPoseFeatureDim : 12u;
        const float biasSlack = (m_ContinuingPoseBias < 0.0f) ? -m_ContinuingPoseBias : 0.0f;

        best.Cost = std::numeric_limits<float>::infinity();

        struct StackItem {
            int32_t NodeIdx = 0;
            float LowerBoundSq = 0.0f;
        };
        std::array<StackItem, 64> stack{};
        int stackTop = 0;
        stack[stackTop++] = { 0, 0.0f };

        const float* featBase = m_NormalizedFeatures.data();
        const float* qPtr = qNorm.data();

        while (stackTop > 0) {
            const StackItem item = stack[--stackTop];
            if (item.LowerBoundSq > best.Cost + biasSlack) {
                continue;
            }
            if (item.NodeIdx < 0 || static_cast<size_t>(item.NodeIdx) >= m_KDNodes.size()) {
                continue;
            }
            ++best.NodesVisited;
            const PoseSearchKDNode& node = m_KDNodes[static_cast<size_t>(item.NodeIdx)];

            if (node.IsLeaf()) {
                const uint32_t endIdx = std::min(node.FirstEntry + node.EntryCount, static_cast<uint32_t>(m_Entries.size()));
                for (uint32_t idx = node.FirstEntry; idx < endIdx; ++idx) {
                    const float* f = featBase + static_cast<size_t>(idx) * kPoseFeatureDim;
                    float distSq = 0.0f;
                    for (uint32_t d = 0; d < evalDims; ++d) {
                        const float diff = f[d] - qPtr[d];
                        distSq += diff * diff;
                    }
                    const PoseSearchEntry& entry = m_Entries[idx];
                    if (entry.ClipIndex == currentClipIndex &&
                        std::abs(entry.SampleTime - currentTime) <= kContinuingTimeTolerance) {
                        distSq += m_ContinuingPoseBias;
                    }
                    ++best.CandidatesEvaluated;
                    if (distSq < best.Cost) {
                        best.Cost = distSq;
                        best.Valid = true;
                        best.EntryIndex = idx;
                        best.ClipIndex = entry.ClipIndex;
                        best.SampleTime = entry.SampleTime;
                    }
                }
                continue;
            }

            const float diff = (node.SplitDim < evalDims) ? (qPtr[node.SplitDim] - node.SplitValue) : 0.0f;
            const bool goLeft = (node.SplitDim >= evalDims) || (diff <= 0.0f);
            const int32_t nearChild = goLeft ? node.LeftChild : node.RightChild;
            const int32_t farChild = goLeft ? node.RightChild : node.LeftChild;
            const float farBoundSq = std::max(item.LowerBoundSq, diff * diff);

            if (farChild >= 0 && farBoundSq <= best.Cost + biasSlack && stackTop < static_cast<int>(stack.size())) {
                stack[stackTop++] = { farChild, farBoundSq };
            }
            if (nearChild >= 0 && stackTop < static_cast<int>(stack.size())) {
                stack[stackTop++] = { nearChild, item.LowerBoundSq };
            }
        }

        return best;
    }

    PoseSearchResult PoseSearchDatabase::QueryLinear(const PoseSearchQuery& query,
                                                     uint32_t currentClipIndex,
                                                     float currentTime) const noexcept {
        PoseSearchResult best{};
        if (m_Entries.empty() || m_NormalizedFeatures.size() != m_Entries.size() * kPoseFeatureDim ||
            !ValidateQueryFinite(query) || !IsFiniteF(currentTime)) {
            return best;
        }

        std::array<float, kPoseFeatureDim> qNorm{};
        NormalizeQuery(query, qNorm);
        const uint32_t evalDims = query.UsePoseFeatures ? kPoseFeatureDim : 12u;
        best.Cost = std::numeric_limits<float>::infinity();

        for (uint32_t idx = 0; idx < static_cast<uint32_t>(m_Entries.size()); ++idx) {
            const float* f = m_NormalizedFeatures.data() + static_cast<size_t>(idx) * kPoseFeatureDim;
            float distSq = 0.0f;
            for (uint32_t d = 0; d < evalDims; ++d) {
                const float diff = f[d] - qNorm[d];
                distSq += diff * diff;
            }
            const PoseSearchEntry& entry = m_Entries[idx];
            if (entry.ClipIndex == currentClipIndex &&
                std::abs(entry.SampleTime - currentTime) <= kContinuingTimeTolerance) {
                distSq += m_ContinuingPoseBias;
            }
            ++best.CandidatesEvaluated;
            if (distSq < best.Cost) {
                best.Cost = distSq;
                best.Valid = true;
                best.EntryIndex = idx;
                best.ClipIndex = entry.ClipIndex;
                best.SampleTime = entry.SampleTime;
            }
        }
        return best;
    }

    bool PoseSearchDatabase::SerializeToKTDC(const SHA256Digest& productKey,
                                             std::vector<uint8_t>& outBytes,
                                             std::string* outError) const {
        if (outError) outError->clear();
        if (m_NormalizedFeatures.size() != m_Entries.size() * kPoseFeatureDim) {
            if (outError) *outError = "Corrupt internal PoseSearchDatabase feature buffer";
            return false;
        }

        BinaryWriteHelper w;
        w.Str(m_Name);
        w.Str(m_CompatibilitySignature);
        w.F32(m_SampleRate);
        w.F32(m_TrajectoryWeight);
        w.F32(m_PoseWeight);
        w.F32(m_VelocityWeight);
        w.F32(m_ContinuingPoseBias);
        w.F32(m_InertializeDuration);

        w.U32(static_cast<uint32_t>(m_ClipRefs.size()));
        for (const auto& ref : m_ClipRefs) w.Str(ref);

        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) w.F32(m_FeatureMeans[d]);
        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) w.F32(m_FeatureInvStdWeight[d]);

        w.U32(static_cast<uint32_t>(m_Entries.size()));
        for (const auto& e : m_Entries) {
            w.U32(e.ClipIndex);
            w.U32(e.Flags);
            w.F32(e.SampleTime);
            w.F32(e.ClipDuration);
        }

        for (const float v : m_NormalizedFeatures) {
            w.F32(v);
        }

        w.U32(static_cast<uint32_t>(m_KDNodes.size()));
        for (const auto& n : m_KDNodes) {
            w.U32(n.SplitDim);
            w.F32(n.SplitValue);
            w.I32(n.LeftChild);
            w.I32(n.RightChild);
            w.U32(n.FirstEntry);
            w.U32(n.EntryCount);
        }

        std::vector<SectionedBinaryWriter::SectionInput> sections(1);
        std::memcpy(sections[0].FourCC, kPoseSearchSectionFourCC, 4u);
        sections[0].SchemaVersion = kPoseSearchSchemaVersion;
        sections[0].Flags = KTDC_SECTION_MANDATORY;
        sections[0].Data = std::move(w.Bytes);
        return SectionedBinaryWriter::Serialize(kPoseSearchKTDCDomain, productKey, sections, outBytes, 0u, outError);
    }

    bool PoseSearchDatabase::DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                               std::shared_ptr<PoseSearchDatabase>& outDb,
                                               std::string* outError) {
        if (outError) outError->clear();
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            return false;
        };

        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kPoseSearchKTDCDomain, outError)) {
            return false;
        }
        std::span<const uint8_t> payload;
        if (reader.ReadSection(kPoseSearchSectionFourCC, kPoseSearchSchemaVersion, payload, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok || payload.empty()) {
            if (outError && outError->empty()) {
                *outError = "Missing or invalid PSDB section in POSE KTDC payload";
            }
            return false;
        }

        BinaryReadHelper r{ payload };
        auto db = std::make_shared<PoseSearchDatabase>();
        db->m_Name = r.Str();
        db->m_CompatibilitySignature = r.Str();
        db->m_SampleRate = r.F32();
        db->m_TrajectoryWeight = r.F32();
        db->m_PoseWeight = r.F32();
        db->m_VelocityWeight = r.F32();
        db->m_ContinuingPoseBias = r.F32();
        db->m_InertializeDuration = r.F32();

        const uint32_t clipCount = r.U32();
        if (!r.Good || clipCount > 100000u) return fail("Invalid PSDB clip count");
        db->m_ClipRefs.resize(clipCount);
        for (uint32_t i = 0; i < clipCount; ++i) {
            db->m_ClipRefs[i] = r.Str();
        }

        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) db->m_FeatureMeans[d] = r.F32();
        for (uint32_t d = 0; d < kPoseFeatureDim; ++d) db->m_FeatureInvStdWeight[d] = r.F32();

        const uint32_t entryCount = r.U32();
        if (!r.Good || entryCount > 2000000u) return fail("Invalid PSDB entry count");
        db->m_Entries.resize(entryCount);
        for (uint32_t i = 0; i < entryCount; ++i) {
            auto& e = db->m_Entries[i];
            e.ClipIndex = r.U32();
            e.Flags = r.U32();
            e.SampleTime = r.F32();
            e.ClipDuration = r.F32();
            if (e.ClipIndex >= clipCount || !IsFiniteF(e.SampleTime) || !IsFiniteF(e.ClipDuration)) {
                return fail("Corrupt PSDB entry metadata");
            }
        }

        const size_t featCount = static_cast<size_t>(entryCount) * kPoseFeatureDim;
        db->m_NormalizedFeatures.resize(featCount);
        for (size_t i = 0; i < featCount; ++i) {
            db->m_NormalizedFeatures[i] = r.F32();
            if (!IsFiniteF(db->m_NormalizedFeatures[i])) return fail("Non-finite PSDB feature");
        }

        const uint32_t nodeCount = r.U32();
        if (!r.Good || nodeCount > 2000000u) return fail("Invalid PSDB KD node count");
        db->m_KDNodes.resize(nodeCount);
        for (uint32_t i = 0; i < nodeCount; ++i) {
            auto& n = db->m_KDNodes[i];
            n.SplitDim = r.U32();
            n.SplitValue = r.F32();
            n.LeftChild = r.I32();
            n.RightChild = r.I32();
            n.FirstEntry = r.U32();
            n.EntryCount = r.U32();
            if (n.SplitDim >= kPoseFeatureDim || !IsFiniteF(n.SplitValue) ||
                n.LeftChild >= static_cast<int32_t>(nodeCount) ||
                n.RightChild >= static_cast<int32_t>(nodeCount) ||
                static_cast<size_t>(n.FirstEntry) + n.EntryCount > entryCount) {
                return fail("Corrupt PSDB KD node bounds");
            }
        }

        if (!r.Good) return fail("Truncated PSDB section");
        db->UpdateTelemetryAccounting();
        outDb = std::move(db);
        return true;
    }

} // namespace Kite
