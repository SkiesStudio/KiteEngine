#include <Kite/QuantizedAnimationClip.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace Kite {

    namespace {

        constexpr float kInvSqrt2 = 0.7071067811865475244f;
        constexpr uint32_t kMaxSerializedCount = 1000000u;

        struct BinWriter {
            std::vector<uint8_t> Bytes;
            void U8(uint8_t v) { Bytes.push_back(v); }
            void U16(uint16_t v) {
                Bytes.push_back(static_cast<uint8_t>(v & 0xFFu));
                Bytes.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
            }
            void U32(uint32_t v) {
                for (int i = 0; i < 4; ++i) {
                    Bytes.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
                }
            }
            void I32(int32_t v) { U32(std::bit_cast<uint32_t>(v)); }
            void F32(float v) { U32(std::bit_cast<uint32_t>(v)); }
            void Vec3(const glm::vec3& v) { F32(v.x); F32(v.y); F32(v.z); }
            void Vec4(const glm::vec4& v) { F32(v.x); F32(v.y); F32(v.z); F32(v.w); }
            void Quat(const glm::quat& q) { F32(q.x); F32(q.y); F32(q.z); F32(q.w); }
            void Str(const std::string& s) {
                U32(static_cast<uint32_t>(s.size()));
                Bytes.insert(Bytes.end(), s.begin(), s.end());
            }
            void Raw(const void* data, size_t size) {
                if (size > 0) {
                    const auto* p = static_cast<const uint8_t*>(data);
                    Bytes.insert(Bytes.end(), p, p + size);
                }
            }
        };

        struct BinReader {
            std::span<const uint8_t> Bytes;
            size_t Offset = 0;
            bool Good = true;

            size_t Left() const noexcept { return Bytes.size() - Offset; }

            uint8_t U8() {
                if (Left() < 1) { Good = false; return 0; }
                return Bytes[Offset++];
            }
            uint16_t U16() {
                if (Left() < 2) { Good = false; return 0; }
                const uint16_t v = static_cast<uint16_t>(Bytes[Offset]) |
                                   (static_cast<uint16_t>(Bytes[Offset + 1]) << 8);
                Offset += 2;
                return v;
            }
            uint32_t U32() {
                if (Left() < 4) { Good = false; return 0; }
                uint32_t v = 0;
                for (int i = 0; i < 4; ++i) {
                    v |= static_cast<uint32_t>(Bytes[Offset++]) << (i * 8);
                }
                return v;
            }
            int32_t I32() { return std::bit_cast<int32_t>(U32()); }
            float F32() { return std::bit_cast<float>(U32()); }
            glm::vec3 Vec3() { const float x = F32(), y = F32(), z = F32(); return glm::vec3(x, y, z); }
            glm::vec4 Vec4() { const float x = F32(), y = F32(), z = F32(), w = F32(); return glm::vec4(x, y, z, w); }
            glm::quat Quat() {
                const float x = F32(), y = F32(), z = F32(), w = F32();
                return glm::quat(w, x, y, z);
            }
            std::string Str() {
                const uint32_t len = U32();
                if (!Good || len > 1048576u || len > Left()) {
                    Good = false;
                    return {};
                }
                std::string out(reinterpret_cast<const char*>(Bytes.data() + Offset), len);
                Offset += len;
                return out;
            }
            void SkipOrCopy(std::vector<uint8_t>& out, size_t size) {
                if (!Good || size > Left()) {
                    Good = false;
                    return;
                }
                out.assign(Bytes.data() + Offset, Bytes.data() + Offset + size);
                Offset += size;
            }
        };

        void AppendU16(std::vector<uint8_t>& blob, uint16_t v) {
            blob.push_back(static_cast<uint8_t>(v & 0xFFu));
            blob.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        }

        void AppendF32(std::vector<uint8_t>& blob, float v) {
            const uint32_t bits = std::bit_cast<uint32_t>(v);
            for (int i = 0; i < 4; ++i) {
                blob.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
            }
        }

        uint16_t ReadU16(const uint8_t* ptr) noexcept {
            uint16_t v = 0;
            std::memcpy(&v, ptr, sizeof(uint16_t));
            return v;
        }

        float ReadF32(const uint8_t* ptr) noexcept {
            uint32_t bits = 0;
            std::memcpy(&bits, ptr, sizeof(uint32_t));
            return std::bit_cast<float>(bits);
        }

        float ReadTrackTimestamp(const QuantizedTrackDesc& track,
                                 const std::vector<uint8_t>& blob,
                                 uint32_t keyIndex,
                                 float clipDuration) noexcept {
            if (track.Flags & QTF_FloatTimestamps) {
                return ReadF32(blob.data() + track.TimeOffsetBytes + static_cast<size_t>(keyIndex) * 4u);
            }
            const uint16_t q = ReadU16(blob.data() + track.TimeOffsetBytes + static_cast<size_t>(keyIndex) * 2u);
            return (static_cast<float>(q) / 65535.0f) * clipDuration;
        }

        size_t FindTrackSegmentWithCursor(const QuantizedTrackDesc& track,
                                          const std::vector<uint8_t>& blob,
                                          float time,
                                          float clipDuration,
                                          uint32_t& cursor) noexcept {
            const uint32_t n = track.KeyCount;
            if (n < 2u) {
                cursor = 0u;
                return 0u;
            }
            uint32_t idx = cursor;
            if (idx + 1u < n) {
                const float tIdx = ReadTrackTimestamp(track, blob, idx, clipDuration);
                if (tIdx <= time) {
                    const float tNext = ReadTrackTimestamp(track, blob, idx + 1u, clipDuration);
                    if (time < tNext) {
                        return idx;
                    }
                    if (idx + 2u < n) {
                        const float tNext2 = ReadTrackTimestamp(track, blob, idx + 2u, clipDuration);
                        if (time < tNext2) {
                            cursor = idx + 1u;
                            return cursor;
                        }
                    }
                }
            }

            uint32_t lo = 0u;
            uint32_t hi = n;
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2u;
                if (ReadTrackTimestamp(track, blob, mid, clipDuration) <= time) {
                    lo = mid + 1u;
                } else {
                    hi = mid;
                }
            }
            idx = (lo > 0u) ? (lo - 1u) : 0u;
            if (idx + 1u >= n) {
                idx = n - 2u;
            }
            cursor = idx;
            return idx;
        }

        glm::vec3 ReadVec3Value(const QuantizedTrackDesc& track,
                                const std::vector<uint8_t>& blob,
                                uint32_t keyIndex) noexcept {
            if (track.Mode == QuantizedTrackMode::QuantizedLinear) {
                const uint8_t* p = blob.data() + track.DataOffsetBytes + static_cast<size_t>(keyIndex) * 6u;
                const glm::vec3 q(
                    static_cast<float>(ReadU16(p + 0u)) / 65535.0f,
                    static_cast<float>(ReadU16(p + 2u)) / 65535.0f,
                    static_cast<float>(ReadU16(p + 4u)) / 65535.0f);
                return track.BoundsMin + q * track.BoundsExtent;
            }
            // RawFloatFallback: stride is 12 bytes (or 36 bytes if cubic tangents present)
            const size_t stride = (track.Flags & QTF_CubicTangents) ? 36u : 12u;
            const uint8_t* p = blob.data() + track.DataOffsetBytes + static_cast<size_t>(keyIndex) * stride;
            return glm::vec3(ReadF32(p + 0u), ReadF32(p + 4u), ReadF32(p + 8u));
        }

        glm::quat ReadQuatValue(const QuantizedTrackDesc& track,
                                const std::vector<uint8_t>& blob,
                                uint32_t keyIndex) noexcept {
            if (track.Mode == QuantizedTrackMode::QuantizedLinear) {
                return QuantizedAnimationClip::UnpackSmallestThreeQuat48(
                    blob.data() + track.DataOffsetBytes + static_cast<size_t>(keyIndex) * 6u);
            }
            const size_t stride = (track.Flags & QTF_CubicTangents) ? 48u : 16u;
            const uint8_t* p = blob.data() + track.DataOffsetBytes + static_cast<size_t>(keyIndex) * stride;
            return glm::quat(ReadF32(p + 12u), ReadF32(p + 0u), ReadF32(p + 4u), ReadF32(p + 8u));
        }

        glm::vec3 EvaluateVec3Track(const QuantizedTrackDesc& track,
                                    const std::vector<uint8_t>& blob,
                                    float time,
                                    float clipDuration,
                                    const glm::vec3& fallback,
                                    uint32_t* cursorPtr) noexcept {
            if (track.Mode == QuantizedTrackMode::Empty || track.KeyCount == 0u) {
                if (cursorPtr) *cursorPtr = 0u;
                return fallback;
            }
            if (track.Mode == QuantizedTrackMode::Constant || track.KeyCount == 1u) {
                if (cursorPtr) *cursorPtr = 0u;
                if (track.Mode == QuantizedTrackMode::Constant) {
                    return glm::vec3(track.ConstantValue.x, track.ConstantValue.y, track.ConstantValue.z);
                }
                return ReadVec3Value(track, blob, 0u);
            }

            const float tFirst = ReadTrackTimestamp(track, blob, 0u, clipDuration);
            if (time <= tFirst) {
                if (cursorPtr) *cursorPtr = 0u;
                return ReadVec3Value(track, blob, 0u);
            }
            const float tLast = ReadTrackTimestamp(track, blob, track.KeyCount - 1u, clipDuration);
            if (time >= tLast) {
                if (cursorPtr) *cursorPtr = track.KeyCount - 2u;
                return ReadVec3Value(track, blob, track.KeyCount - 1u);
            }

            uint32_t localCursor = cursorPtr ? *cursorPtr : 0u;
            const size_t idx = FindTrackSegmentWithCursor(track, blob, time, clipDuration, localCursor);
            if (cursorPtr) *cursorPtr = localCursor;

            const float ta = ReadTrackTimestamp(track, blob, static_cast<uint32_t>(idx), clipDuration);
            const glm::vec3 a = ReadVec3Value(track, blob, static_cast<uint32_t>(idx));
            if (track.Interpolation == AnimationInterpolation::Step) {
                return a;
            }
            const glm::vec3 b = ReadVec3Value(track, blob, static_cast<uint32_t>(idx + 1u));
            if (track.Interpolation == AnimationInterpolation::StepNext) {
                return time == ta ? a : b;
            }
            const float tb = ReadTrackTimestamp(track, blob, static_cast<uint32_t>(idx + 1u), clipDuration);
            const float duration = tb - ta;
            const float factor = (duration > 1e-8f) ? ((time - ta) / duration) : 0.0f;

            if (track.Interpolation == AnimationInterpolation::CubicSpline && (track.Flags & QTF_CubicTangents)) {
                const uint8_t* pa = blob.data() + track.DataOffsetBytes + idx * 36u;
                const uint8_t* pb = blob.data() + track.DataOffsetBytes + (idx + 1u) * 36u;
                const glm::vec3 aOut(ReadF32(pa + 24u), ReadF32(pa + 28u), ReadF32(pa + 32u));
                const glm::vec3 bIn(ReadF32(pb + 12u), ReadF32(pb + 16u), ReadF32(pb + 20u));
                const float t2 = factor * factor;
                const float t3 = t2 * factor;
                return a * (2.0f * t3 - 3.0f * t2 + 1.0f) + aOut * (duration * (t3 - 2.0f * t2 + factor)) +
                       b * (-2.0f * t3 + 3.0f * t2) + bIn * (duration * (t3 - t2));
            }

            return glm::mix(a, b, factor);
        }

        glm::quat EvaluateQuatTrack(const QuantizedTrackDesc& track,
                                    const std::vector<uint8_t>& blob,
                                    float time,
                                    float clipDuration,
                                    const glm::quat& fallback,
                                    uint32_t* cursorPtr) noexcept {
            if (track.Mode == QuantizedTrackMode::Empty || track.KeyCount == 0u) {
                if (cursorPtr) *cursorPtr = 0u;
                return fallback;
            }
            if (track.Mode == QuantizedTrackMode::Constant || track.KeyCount == 1u) {
                if (cursorPtr) *cursorPtr = 0u;
                if (track.Mode == QuantizedTrackMode::Constant) {
                    const glm::quat q(track.ConstantValue.w, track.ConstantValue.x, track.ConstantValue.y, track.ConstantValue.z);
                    return glm::dot(q, q) > 1e-12f ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                }
                const glm::quat q = ReadQuatValue(track, blob, 0u);
                return glm::dot(q, q) > 1e-12f ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }

            const float tFirst = ReadTrackTimestamp(track, blob, 0u, clipDuration);
            if (time <= tFirst) {
                if (cursorPtr) *cursorPtr = 0u;
                const glm::quat q = ReadQuatValue(track, blob, 0u);
                return glm::dot(q, q) > 1e-12f ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const float tLast = ReadTrackTimestamp(track, blob, track.KeyCount - 1u, clipDuration);
            if (time >= tLast) {
                if (cursorPtr) *cursorPtr = track.KeyCount - 2u;
                const glm::quat q = ReadQuatValue(track, blob, track.KeyCount - 1u);
                return glm::dot(q, q) > 1e-12f ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }

            uint32_t localCursor = cursorPtr ? *cursorPtr : 0u;
            const size_t idx = FindTrackSegmentWithCursor(track, blob, time, clipDuration, localCursor);
            if (cursorPtr) *cursorPtr = localCursor;

            const float ta = ReadTrackTimestamp(track, blob, static_cast<uint32_t>(idx), clipDuration);
            const glm::quat aRaw = ReadQuatValue(track, blob, static_cast<uint32_t>(idx));
            if (track.Interpolation == AnimationInterpolation::Step) {
                return glm::dot(aRaw, aRaw) > 1e-12f ? glm::normalize(aRaw) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const glm::quat bRaw = ReadQuatValue(track, blob, static_cast<uint32_t>(idx + 1u));
            if (track.Interpolation == AnimationInterpolation::StepNext) {
                const glm::quat chosen = (time == ta) ? aRaw : bRaw;
                return glm::dot(chosen, chosen) > 1e-12f ? glm::normalize(chosen) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }

            const float tb = ReadTrackTimestamp(track, blob, static_cast<uint32_t>(idx + 1u), clipDuration);
            const float duration = tb - ta;
            const float factor = (duration > 1e-8f) ? ((time - ta) / duration) : 0.0f;

            if (track.Interpolation == AnimationInterpolation::CubicSpline && (track.Flags & QTF_CubicTangents)) {
                const uint8_t* pa = blob.data() + track.DataOffsetBytes + idx * 48u;
                const uint8_t* pb = blob.data() + track.DataOffsetBytes + (idx + 1u) * 48u;
                const glm::quat aOut(ReadF32(pa + 44u), ReadF32(pa + 32u), ReadF32(pa + 36u), ReadF32(pa + 40u));
                const glm::quat bIn(ReadF32(pb + 28u), ReadF32(pb + 16u), ReadF32(pb + 20u), ReadF32(pb + 24u));
                const float t2 = factor * factor;
                const float t3 = t2 * factor;
                const glm::quat val = aRaw * (2.0f * t3 - 3.0f * t2 + 1.0f) + aOut * (duration * (t3 - 2.0f * t2 + factor)) +
                                      bRaw * (-2.0f * t3 + 3.0f * t2) + bIn * (duration * (t3 - t2));
                return glm::dot(val, val) > 1e-12f ? glm::normalize(val) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }

            glm::quat first = glm::normalize(aRaw);
            glm::quat second = glm::normalize(bRaw);
            if (glm::dot(first, second) < 0.0f) {
                second = -second;
            }
            const glm::quat res = glm::slerp(first, second, factor);
            return glm::dot(res, res) > 1e-12f ? glm::normalize(res) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }

        float QuaternionAngularErrorRadians(const glm::quat& aIn, const glm::quat& bIn) noexcept {
            const glm::dquat a = glm::normalize(glm::dquat(aIn.w, aIn.x, aIn.y, aIn.z));
            const glm::dquat b = glm::normalize(glm::dquat(bIn.w, bIn.x, bIn.y, bIn.z));
            const double d = std::clamp(std::abs(glm::dot(a, b)), 0.0, 1.0);
            return static_cast<float>(2.0 * std::acos(d));
        }

        void AppendTimestamps(std::vector<uint8_t>& blob,
                              const std::vector<float>& times,
                              float clipDuration,
                              bool useFloatTimestamps) {
            if (useFloatTimestamps || clipDuration <= 1e-8f) {
                for (float t : times) {
                    AppendF32(blob, t);
                }
            } else {
                for (float t : times) {
                    const float norm = std::clamp(t / clipDuration, 0.0f, 1.0f);
                    const uint16_t q = static_cast<uint16_t>(std::lround(norm * 65535.0f));
                    AppendU16(blob, q);
                }
            }
        }

        bool CompressVec3Track(const std::vector<Keyframe<glm::vec3>>& keys,
                               AnimationInterpolation interp,
                               float clipDuration,
                               float maxAllowedError,
                               bool forceRawHighPrecision,
                               QuantizedTrackDesc& outDesc,
                               std::vector<uint8_t>& blob,
                               float& outMaxErr,
                               QuantizedClipCompressionStats* stats) {
            outDesc = {};
            outDesc.Interpolation = interp;
            outMaxErr = 0.0f;

            if (keys.empty()) {
                outDesc.Mode = QuantizedTrackMode::Empty;
                return true;
            }

            if (keys.size() == 1u) {
                outDesc.Mode = QuantizedTrackMode::Constant;
                outDesc.KeyCount = 1u;
                outDesc.ConstantValue = glm::vec4(keys[0].Value, 0.0f);
                if (stats) stats->ConstantTrackCount++;
                return true;
            }

            if (interp != AnimationInterpolation::CubicSpline) {
                bool isConstant = true;
                for (size_t i = 1; i < keys.size(); ++i) {
                    if (glm::length(keys[i].Value - keys[0].Value) > 1e-5f) {
                        isConstant = false;
                        break;
                    }
                }
                if (isConstant) {
                    outDesc.Mode = QuantizedTrackMode::Constant;
                    outDesc.KeyCount = 1u;
                    outDesc.ConstantValue = glm::vec4(keys[0].Value, 0.0f);
                    if (stats) stats->ConstantTrackCount++;
                    return true;
                }
            }

            std::vector<float> times(keys.size());
            glm::vec3 lo(std::numeric_limits<float>::max());
            glm::vec3 hi(-std::numeric_limits<float>::max());
            for (size_t i = 0; i < keys.size(); ++i) {
                times[i] = keys[i].TimeStamp;
                lo = glm::min(lo, keys[i].Value);
                hi = glm::max(hi, keys[i].Value);
            }
            const glm::vec3 extent = glm::max(hi - lo, glm::vec3(0.0f));
            const float maxExtent = std::max({ extent.x, extent.y, extent.z });

            auto evaluateSourceVec3 = [&](float t) -> glm::vec3 {
                AnimationChannel tmp;
                tmp.PositionsInterpolation = interp;
                tmp.Positions = keys;
                return tmp.InterpolatePosition(t);
            };

            if (interp != AnimationInterpolation::CubicSpline &&
                !forceRawHighPrecision &&
                maxExtent <= 30.0f &&
                clipDuration > 1e-6f) {
                for (int timePass = 0; timePass < 2; ++timePass) {
                    const bool useFloatTimes = (timePass == 1);
                    const size_t savedBlobSize = blob.size();

                    QuantizedTrackDesc candidate;
                    candidate.Mode = QuantizedTrackMode::QuantizedLinear;
                    candidate.Interpolation = interp;
                    candidate.Flags = useFloatTimes ? QTF_FloatTimestamps : QTF_None;
                    candidate.KeyCount = static_cast<uint32_t>(keys.size());
                    candidate.BoundsMin = lo;
                    candidate.BoundsExtent = extent;
                    candidate.TimeOffsetBytes = static_cast<uint32_t>(blob.size());
                    AppendTimestamps(blob, times, clipDuration, useFloatTimes);
                    candidate.DataOffsetBytes = static_cast<uint32_t>(blob.size());

                    for (const auto& k : keys) {
                        for (int axis = 0; axis < 3; ++axis) {
                            const float norm = (extent[axis] > 1e-8f)
                                ? std::clamp((k.Value[axis] - lo[axis]) / extent[axis], 0.0f, 1.0f)
                                : 0.0f;
                            const uint16_t q = static_cast<uint16_t>(std::lround(norm * 65535.0f));
                            AppendU16(blob, q);
                        }
                    }

                    // Measure exact reconstruction + segment midpoint error against source curve.
                    float worstErr = 0.0f;
                    uint32_t cursor = 0u;
                    for (size_t i = 0; i < keys.size(); ++i) {
                        const float t = keys[i].TimeStamp;
                        const glm::vec3 dec = EvaluateVec3Track(candidate, blob, t, clipDuration, keys[0].Value, &cursor);
                        worstErr = std::max(worstErr, glm::length(dec - evaluateSourceVec3(t)));
                        if (i + 1u < keys.size()) {
                            const float tm = 0.5f * (keys[i].TimeStamp + keys[i + 1u].TimeStamp);
                            const glm::vec3 decMid = EvaluateVec3Track(candidate, blob, tm, clipDuration, keys[0].Value, &cursor);
                            worstErr = std::max(worstErr, glm::length(decMid - evaluateSourceVec3(tm)));
                        }
                    }

                    if (worstErr <= maxAllowedError) {
                        outDesc = candidate;
                        outMaxErr = worstErr;
                        if (stats) stats->QuantizedTrackCount++;
                        return true;
                    }
                    blob.resize(savedBlobSize);
                }
            }

            // Raw float fallback (preserves tangents only if CubicSpline).
            const bool keepCubic = (interp == AnimationInterpolation::CubicSpline);
            const bool floatTimes = (clipDuration <= 1e-6f) || forceRawHighPrecision;
            outDesc.Mode = QuantizedTrackMode::RawFloatFallback;
            outDesc.Interpolation = interp;
            outDesc.Flags = static_cast<uint8_t>((floatTimes ? QTF_FloatTimestamps : QTF_None) |
                                                 (keepCubic ? QTF_CubicTangents : QTF_None));
            outDesc.KeyCount = static_cast<uint32_t>(keys.size());
            outDesc.TimeOffsetBytes = static_cast<uint32_t>(blob.size());
            AppendTimestamps(blob, times, clipDuration, floatTimes);
            outDesc.DataOffsetBytes = static_cast<uint32_t>(blob.size());
            for (const auto& k : keys) {
                AppendF32(blob, k.Value.x);
                AppendF32(blob, k.Value.y);
                AppendF32(blob, k.Value.z);
                if (keepCubic) {
                    AppendF32(blob, k.InTangent.x);
                    AppendF32(blob, k.InTangent.y);
                    AppendF32(blob, k.InTangent.z);
                    AppendF32(blob, k.OutTangent.x);
                    AppendF32(blob, k.OutTangent.y);
                    AppendF32(blob, k.OutTangent.z);
                }
            }
            if (stats) stats->RawFallbackTrackCount++;
            return true;
        }

        bool CompressQuatTrack(const std::vector<Keyframe<glm::quat>>& keys,
                               AnimationInterpolation interp,
                               float clipDuration,
                               float maxAllowedErrorRad,
                               bool forceRawHighPrecision,
                               QuantizedTrackDesc& outDesc,
                               std::vector<uint8_t>& blob,
                               float& outMaxErrRad,
                               QuantizedClipCompressionStats* stats) {
            outDesc = {};
            outDesc.Interpolation = interp;
            outMaxErrRad = 0.0f;

            if (keys.empty()) {
                outDesc.Mode = QuantizedTrackMode::Empty;
                return true;
            }

            const glm::quat q0 = glm::normalize(keys[0].Value);
            if (keys.size() == 1u) {
                outDesc.Mode = QuantizedTrackMode::Constant;
                outDesc.KeyCount = 1u;
                outDesc.ConstantValue = glm::vec4(q0.x, q0.y, q0.z, q0.w);
                if (stats) stats->ConstantTrackCount++;
                return true;
            }

            if (interp != AnimationInterpolation::CubicSpline) {
                bool isConstant = true;
                for (size_t i = 1; i < keys.size(); ++i) {
                    if (QuaternionAngularErrorRadians(keys[i].Value, q0) > 1e-4f) {
                        isConstant = false;
                        break;
                    }
                }
                if (isConstant) {
                    outDesc.Mode = QuantizedTrackMode::Constant;
                    outDesc.KeyCount = 1u;
                    outDesc.ConstantValue = glm::vec4(q0.x, q0.y, q0.z, q0.w);
                    if (stats) stats->ConstantTrackCount++;
                    return true;
                }
            }

            std::vector<float> times(keys.size());
            for (size_t i = 0; i < keys.size(); ++i) {
                times[i] = keys[i].TimeStamp;
            }

            auto evaluateSourceQuat = [&](float t) -> glm::quat {
                AnimationChannel tmp;
                tmp.RotationsInterpolation = interp;
                tmp.Rotations = keys;
                return tmp.InterpolateRotation(t);
            };

            if (interp != AnimationInterpolation::CubicSpline &&
                !forceRawHighPrecision &&
                clipDuration > 1e-6f) {
                for (int timePass = 0; timePass < 2; ++timePass) {
                    const bool useFloatTimes = (timePass == 1);
                    const size_t savedBlobSize = blob.size();

                    QuantizedTrackDesc candidate;
                    candidate.Mode = QuantizedTrackMode::QuantizedLinear;
                    candidate.Interpolation = interp;
                    candidate.Flags = useFloatTimes ? QTF_FloatTimestamps : QTF_None;
                    candidate.KeyCount = static_cast<uint32_t>(keys.size());
                    candidate.TimeOffsetBytes = static_cast<uint32_t>(blob.size());
                    AppendTimestamps(blob, times, clipDuration, useFloatTimes);
                    candidate.DataOffsetBytes = static_cast<uint32_t>(blob.size());

                    for (const auto& k : keys) {
                        uint8_t packed[6]{};
                        QuantizedAnimationClip::PackSmallestThreeQuat48(k.Value, packed);
                        blob.insert(blob.end(), packed, packed + 6);
                    }

                    float worstErr = 0.0f;
                    uint32_t cursor = 0u;
                    for (size_t i = 0; i < keys.size(); ++i) {
                        const float t = keys[i].TimeStamp;
                        const glm::quat dec = EvaluateQuatTrack(candidate, blob, t, clipDuration, q0, &cursor);
                        worstErr = std::max(worstErr, QuaternionAngularErrorRadians(dec, evaluateSourceQuat(t)));
                        if (i + 1u < keys.size()) {
                            const float tm = 0.5f * (keys[i].TimeStamp + keys[i + 1u].TimeStamp);
                            const glm::quat decMid = EvaluateQuatTrack(candidate, blob, tm, clipDuration, q0, &cursor);
                            worstErr = std::max(worstErr, QuaternionAngularErrorRadians(decMid, evaluateSourceQuat(tm)));
                        }
                    }

                    if (worstErr <= maxAllowedErrorRad) {
                        outDesc = candidate;
                        outMaxErrRad = worstErr;
                        if (stats) stats->QuantizedTrackCount++;
                        return true;
                    }
                    blob.resize(savedBlobSize);
                }
            }

            const bool keepCubic = (interp == AnimationInterpolation::CubicSpline);
            const bool floatTimes = (clipDuration <= 1e-6f) || forceRawHighPrecision;
            outDesc.Mode = QuantizedTrackMode::RawFloatFallback;
            outDesc.Interpolation = interp;
            outDesc.Flags = static_cast<uint8_t>((floatTimes ? QTF_FloatTimestamps : QTF_None) |
                                                 (keepCubic ? QTF_CubicTangents : QTF_None));
            outDesc.KeyCount = static_cast<uint32_t>(keys.size());
            outDesc.TimeOffsetBytes = static_cast<uint32_t>(blob.size());
            AppendTimestamps(blob, times, clipDuration, floatTimes);
            outDesc.DataOffsetBytes = static_cast<uint32_t>(blob.size());
            for (const auto& k : keys) {
                const glm::quat qn = glm::normalize(k.Value);
                AppendF32(blob, qn.x);
                AppendF32(blob, qn.y);
                AppendF32(blob, qn.z);
                AppendF32(blob, qn.w);
                if (keepCubic) {
                    AppendF32(blob, k.InTangent.x);
                    AppendF32(blob, k.InTangent.y);
                    AppendF32(blob, k.InTangent.z);
                    AppendF32(blob, k.InTangent.w);
                    AppendF32(blob, k.OutTangent.x);
                    AppendF32(blob, k.OutTangent.y);
                    AppendF32(blob, k.OutTangent.z);
                    AppendF32(blob, k.OutTangent.w);
                }
            }
            if (stats) stats->RawFallbackTrackCount++;
            return true;
        }

        bool ValidateTrackRange(const QuantizedTrackDesc& track, size_t blobSize, size_t elementBytes, bool isFloat3or4) noexcept {
            if (track.Mode == QuantizedTrackMode::Empty || track.Mode == QuantizedTrackMode::Constant) {
                return true;
            }
            if (track.KeyCount == 0u || track.KeyCount > kMaxSerializedCount) {
                return false;
            }
            const size_t timeStride = (track.Flags & QTF_FloatTimestamps) ? 4u : 2u;
            const size_t timeBytes = static_cast<size_t>(track.KeyCount) * timeStride;
            const size_t dataBytes = static_cast<size_t>(track.KeyCount) * elementBytes;
            if (static_cast<size_t>(track.TimeOffsetBytes) > blobSize ||
                timeBytes > blobSize - static_cast<size_t>(track.TimeOffsetBytes)) {
                return false;
            }
            if (static_cast<size_t>(track.DataOffsetBytes) > blobSize ||
                dataBytes > blobSize - static_cast<size_t>(track.DataOffsetBytes)) {
                return false;
            }
            (void)isFloat3or4;
            return true;
        }

        void SerializeTrackDesc(BinWriter& w, const QuantizedTrackDesc& t) {
            w.U8(static_cast<uint8_t>(t.Mode));
            w.U8(static_cast<uint8_t>(t.Interpolation));
            w.U8(t.Flags);
            w.U8(0u);
            w.U32(t.KeyCount);
            w.Vec4(t.ConstantValue);
            w.Vec3(t.BoundsMin);
            w.Vec3(t.BoundsExtent);
            w.U32(t.TimeOffsetBytes);
            w.U32(t.DataOffsetBytes);
        }

        QuantizedTrackDesc DeserializeTrackDesc(BinReader& r) {
            QuantizedTrackDesc t;
            t.Mode = static_cast<QuantizedTrackMode>(r.U8());
            t.Interpolation = static_cast<AnimationInterpolation>(r.U8());
            t.Flags = r.U8();
            (void)r.U8();
            t.KeyCount = r.U32();
            t.ConstantValue = r.Vec4();
            t.BoundsMin = r.Vec3();
            t.BoundsExtent = r.Vec3();
            t.TimeOffsetBytes = r.U32();
            t.DataOffsetBytes = r.U32();
            return t;
        }

    } // namespace

    uint32_t QuantizedAnimationClip::GetMemoryTelemetryDomainId() {
        static const uint32_t s_DomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
            "AnimationClips", MemoryDomainKind::PhysicalBacking);
        return s_DomainId;
    }

    uint64_t QuantizedAnimationClip::ComputeResidentByteSize() const noexcept {
        uint64_t bytes = m_Channels.size() * sizeof(QuantizedChannelDesc) + m_Blob.size();
        for (const auto& ch : m_Channels) {
            bytes += ch.BoneName.size();
        }
        for (const auto& curve : m_Curves) {
            bytes += curve.Keys.size() * sizeof(Keyframe<float>) + curve.Name.size() + curve.Id.size();
        }
        bytes += m_Events.size() * sizeof(AnimationEventDefinition);
        bytes += m_SyncMarkers.size() * sizeof(SyncMarkerDefinition);
        return bytes;
    }

    void QuantizedAnimationClip::UpdateTelemetryAccounting() noexcept {
        const uint64_t desired = ComputeResidentByteSize();
        if (desired == m_TrackedTelemetryBytes) {
            return;
        }
        const uint32_t domainId = GetMemoryTelemetryDomainId();
        auto& registry = MemoryTelemetryRegistry::Get();
        if (m_TrackedTelemetryBytes > 0u) {
            registry.RecordFree(domainId, m_TrackedTelemetryBytes);
        }
        m_TrackedTelemetryBytes = desired;
        if (desired > 0u) {
            registry.RecordAlloc(domainId, desired);
        }
    }

    void QuantizedAnimationClip::ReleaseTelemetryAccounting() noexcept {
        if (m_TrackedTelemetryBytes > 0u) {
            MemoryTelemetryRegistry::Get().RecordFree(GetMemoryTelemetryDomainId(), m_TrackedTelemetryBytes);
            m_TrackedTelemetryBytes = 0u;
        }
    }

    QuantizedAnimationClip::~QuantizedAnimationClip() {
        ReleaseTelemetryAccounting();
    }

    QuantizedAnimationClip::QuantizedAnimationClip(const QuantizedAnimationClip& other)
        : m_Name(other.m_Name),
          m_CompatibilitySignature(other.m_CompatibilitySignature),
          m_Duration(other.m_Duration),
          m_TicksPerSecond(other.m_TicksPerSecond),
          m_Channels(other.m_Channels),
          m_BoneChannelMap(other.m_BoneChannelMap),
          m_Blob(other.m_Blob),
          m_Events(other.m_Events),
          m_SyncMarkers(other.m_SyncMarkers),
          m_RootMotion(other.m_RootMotion),
          m_Curves(other.m_Curves) {
        UpdateTelemetryAccounting();
    }

    QuantizedAnimationClip& QuantizedAnimationClip::operator=(const QuantizedAnimationClip& other) {
        if (this == &other) return *this;
        ReleaseTelemetryAccounting();
        m_Name = other.m_Name;
        m_CompatibilitySignature = other.m_CompatibilitySignature;
        m_Duration = other.m_Duration;
        m_TicksPerSecond = other.m_TicksPerSecond;
        m_Channels = other.m_Channels;
        m_BoneChannelMap = other.m_BoneChannelMap;
        m_Blob = other.m_Blob;
        m_Events = other.m_Events;
        m_SyncMarkers = other.m_SyncMarkers;
        m_RootMotion = other.m_RootMotion;
        m_Curves = other.m_Curves;
        UpdateTelemetryAccounting();
        return *this;
    }

    QuantizedAnimationClip::QuantizedAnimationClip(QuantizedAnimationClip&& other) noexcept
        : m_Name(std::move(other.m_Name)),
          m_CompatibilitySignature(std::move(other.m_CompatibilitySignature)),
          m_Duration(other.m_Duration),
          m_TicksPerSecond(other.m_TicksPerSecond),
          m_Channels(std::move(other.m_Channels)),
          m_BoneChannelMap(std::move(other.m_BoneChannelMap)),
          m_Blob(std::move(other.m_Blob)),
          m_Events(std::move(other.m_Events)),
          m_SyncMarkers(std::move(other.m_SyncMarkers)),
          m_RootMotion(std::move(other.m_RootMotion)),
          m_Curves(std::move(other.m_Curves)),
          m_TrackedTelemetryBytes(other.m_TrackedTelemetryBytes) {
        other.m_TrackedTelemetryBytes = 0u;
    }

    QuantizedAnimationClip& QuantizedAnimationClip::operator=(QuantizedAnimationClip&& other) noexcept {
        if (this == &other) return *this;
        ReleaseTelemetryAccounting();
        m_Name = std::move(other.m_Name);
        m_CompatibilitySignature = std::move(other.m_CompatibilitySignature);
        m_Duration = other.m_Duration;
        m_TicksPerSecond = other.m_TicksPerSecond;
        m_Channels = std::move(other.m_Channels);
        m_BoneChannelMap = std::move(other.m_BoneChannelMap);
        m_Blob = std::move(other.m_Blob);
        m_Events = std::move(other.m_Events);
        m_SyncMarkers = std::move(other.m_SyncMarkers);
        m_RootMotion = std::move(other.m_RootMotion);
        m_Curves = std::move(other.m_Curves);
        m_TrackedTelemetryBytes = other.m_TrackedTelemetryBytes;
        other.m_TrackedTelemetryBytes = 0u;
        return *this;
    }

    void QuantizedAnimationClip::PackSmallestThreeQuat48(const glm::quat& qIn, uint8_t outBytes[6]) noexcept {
        glm::quat q = (glm::dot(qIn, qIn) > 1e-12f) ? glm::normalize(qIn) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const float c[4] = { q.x, q.y, q.z, q.w };
        uint32_t largestIdx = 0u;
        float maxAbs = std::abs(c[0]);
        for (uint32_t i = 1u; i < 4u; ++i) {
            const float a = std::abs(c[i]);
            if (a > maxAbs) {
                maxAbs = a;
                largestIdx = i;
            }
        }
        const float sign = (c[largestIdx] < 0.0f) ? -1.0f : 1.0f;
        uint32_t packed3[3]{};
        int dst = 0;
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (i == largestIdx) continue;
            const float v = std::clamp((c[i] * sign) / kInvSqrt2, -1.0f, 1.0f);
            const float norm = v * 0.5f + 0.5f;
            packed3[dst++] = static_cast<uint32_t>(std::clamp<long>(std::lround(norm * 32767.0f), 0L, 32767L));
        }
        const uint64_t word =
            (static_cast<uint64_t>(largestIdx) & 3ull) |
            (static_cast<uint64_t>(packed3[0]) << 2u) |
            (static_cast<uint64_t>(packed3[1]) << 17u) |
            (static_cast<uint64_t>(packed3[2]) << 32u);
        for (int b = 0; b < 6; ++b) {
            outBytes[b] = static_cast<uint8_t>((word >> (b * 8)) & 0xFFull);
        }
    }

    glm::quat QuantizedAnimationClip::UnpackSmallestThreeQuat48(const uint8_t inBytes[6]) noexcept {
        uint64_t word = 0ull;
        for (int b = 0; b < 6; ++b) {
            word |= static_cast<uint64_t>(inBytes[b]) << (b * 8);
        }
        const uint32_t largestIdx = static_cast<uint32_t>(word & 3ull);
        const uint32_t p0 = static_cast<uint32_t>((word >> 2u) & 0x7FFFull);
        const uint32_t p1 = static_cast<uint32_t>((word >> 17u) & 0x7FFFull);
        const uint32_t p2 = static_cast<uint32_t>((word >> 32u) & 0x7FFFull);
        const uint32_t packed3[3] = { p0, p1, p2 };

        float comp[4]{};
        float sumSq = 0.0f;
        int src = 0;
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (i == largestIdx) continue;
            const float v = ((static_cast<float>(packed3[src++]) / 32767.0f) * 2.0f - 1.0f) * kInvSqrt2;
            comp[i] = v;
            sumSq += v * v;
        }
        comp[largestIdx] = std::sqrt(std::max(0.0f, 1.0f - sumSq));
        return glm::normalize(glm::quat(comp[3], comp[0], comp[1], comp[2]));
    }

    bool QuantizedAnimationClip::CompressFromClip(const AnimationClip& src,
                                                  const std::string& compatibilitySignature,
                                                  QuantizedAnimationClip& outClip,
                                                  QuantizedClipCompressionStats* outStats,
                                                  std::string* outError) {
        std::vector<std::string> errors;
        if (!src.Validate(nullptr, &errors)) {
            if (outError) {
                *outError = errors.empty() ? "Source AnimationClip failed validation" : errors.front();
            }
            return false;
        }

        QuantizedAnimationClip candidate;
        candidate.m_Name = src.GetName();
        candidate.m_CompatibilitySignature = compatibilitySignature;
        candidate.m_Duration = src.GetDuration();
        candidate.m_TicksPerSecond = src.GetTicksPerSecond();
        candidate.m_Events = src.GetEvents();
        candidate.m_SyncMarkers = src.GetSyncMarkers();
        candidate.m_RootMotion = src.GetRootMotion();
        candidate.m_Curves = src.GetCurves();

        QuantizedClipCompressionStats localStats;
        const auto& channels = src.GetChannels();
        candidate.m_Channels.reserve(channels.size());
        localStats.ChannelCount = static_cast<uint32_t>(channels.size());

        const RootMotionConfig& rm = src.GetRootMotion();
        for (size_t cIdx = 0; cIdx < channels.size(); ++cIdx) {
            const AnimationChannel& ch = channels[cIdx];
            localStats.UncompressedKeyBytes += ch.Positions.size() * sizeof(Keyframe<glm::vec3>);
            localStats.UncompressedKeyBytes += ch.Rotations.size() * sizeof(Keyframe<glm::quat>);
            localStats.UncompressedKeyBytes += ch.Scales.size() * sizeof(Keyframe<glm::vec3>);

            const bool isRootMotionBone =
                (rm.Mode == RootMotionMode::RootBone && cIdx == 0u) ||
                (rm.Mode == RootMotionMode::LocomotionBone && ch.BoneName == rm.LocomotionBone);

            QuantizedChannelDesc qCh;
            qCh.BoneName = ch.BoneName;
            qCh.BoneIndex = ch.BoneIndex;

            float posErr = 0.0f;
            float rotErr = 0.0f;
            float scaleErr = 0.0f;
            CompressVec3Track(ch.Positions, ch.PositionsInterpolation, candidate.m_Duration,
                              kQuantizedClipMaxPosErrorMeters, isRootMotionBone,
                              qCh.Position, candidate.m_Blob, posErr, &localStats);
            CompressQuatTrack(ch.Rotations, ch.RotationsInterpolation, candidate.m_Duration,
                              kQuantizedClipMaxRotErrorRadians, isRootMotionBone,
                              qCh.Rotation, candidate.m_Blob, rotErr, &localStats);
            CompressVec3Track(ch.Scales, ch.ScalesInterpolation, candidate.m_Duration,
                              1e-4f, false,
                              qCh.Scale, candidate.m_Blob, scaleErr, &localStats);

            localStats.MaxPositionErrorMeters = std::max(localStats.MaxPositionErrorMeters, posErr);
            localStats.MaxRotationErrorRadians = std::max(localStats.MaxRotationErrorRadians, rotErr);
            localStats.MaxScaleError = std::max(localStats.MaxScaleError, scaleErr);

            candidate.m_BoneChannelMap[qCh.BoneName] = static_cast<uint32_t>(candidate.m_Channels.size());
            candidate.m_Channels.push_back(std::move(qCh));
        }

        candidate.UpdateTelemetryAccounting();
        outClip = std::move(candidate);

        if (outStats) {
            std::vector<uint8_t> tmpBytes;
            outClip.SerializeToKTDC(SHA256Digest{}, tmpBytes, nullptr);
            localStats.CompressedKTDCBytes = tmpBytes.size();
            *outStats = localStats;
        }
        return true;
    }

    bool QuantizedAnimationClip::SerializeToKTDC(const SHA256Digest& productKey,
                                                 std::vector<uint8_t>& outBytes,
                                                 std::string* outError) const {
        BinWriter w;
        w.Str(m_Name);
        w.Str(m_CompatibilitySignature);
        w.F32(m_Duration);
        w.F32(m_TicksPerSecond);

        w.U32(static_cast<uint32_t>(m_RootMotion.Mode));
        w.Str(m_RootMotion.LocomotionBone);
        w.U8(m_RootMotion.ExtractTranslationX ? 1u : 0u);
        w.U8(m_RootMotion.ExtractTranslationZ ? 1u : 0u);
        w.U8(m_RootMotion.ExtractYaw ? 1u : 0u);
        w.U8(0u);

        w.U32(static_cast<uint32_t>(m_Events.size()));
        for (const auto& ev : m_Events) {
            w.Str(ev.Id);
            w.Str(ev.Name);
            w.F32(ev.Time);
            w.Str(ev.StringParam);
            w.F32(ev.FloatParam);
            w.I32(ev.IntParam);
            w.Str(ev.JointRef);
        }

        w.U32(static_cast<uint32_t>(m_SyncMarkers.size()));
        for (const auto& mk : m_SyncMarkers) {
            w.Str(mk.Id);
            w.Str(mk.Name);
            w.F32(mk.Time);
        }

        w.U32(static_cast<uint32_t>(m_Curves.size()));
        for (const auto& cv : m_Curves) {
            w.Str(cv.Id);
            w.Str(cv.Name);
            w.U32(static_cast<uint32_t>(cv.Interpolation));
            w.U32(static_cast<uint32_t>(cv.Keys.size()));
            const bool cubic = (cv.Interpolation == AnimationInterpolation::CubicSpline);
            for (const auto& k : cv.Keys) {
                w.F32(k.TimeStamp);
                w.F32(k.Value);
                if (cubic) {
                    w.F32(k.InTangent.x);
                    w.F32(k.OutTangent.x);
                }
            }
        }

        w.U32(static_cast<uint32_t>(m_Channels.size()));
        for (const auto& ch : m_Channels) {
            w.Str(ch.BoneName);
            w.I32(ch.BoneIndex);
            SerializeTrackDesc(w, ch.Position);
            SerializeTrackDesc(w, ch.Rotation);
            SerializeTrackDesc(w, ch.Scale);
        }

        w.U32(static_cast<uint32_t>(m_Blob.size()));
        w.Raw(m_Blob.data(), m_Blob.size());

        SectionedBinaryWriter::SectionInput sec;
        std::memcpy(sec.FourCC, kQuantizedClipSectionFourCC, 4);
        sec.SchemaVersion = kQuantizedClipSchemaVersion;
        sec.Flags = KTDC_SECTION_MANDATORY;
        sec.Data = std::move(w.Bytes);

        return SectionedBinaryWriter::Serialize(
            kAnimationClipKTDCDomain, productKey, { std::move(sec) }, outBytes, 0u, outError);
    }

    bool QuantizedAnimationClip::DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                                     std::shared_ptr<QuantizedAnimationClip>& outClip,
                                                     std::string* outError) {
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kAnimationClipKTDCDomain, outError) ||
            !reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> payload;
        if (reader.ReadSection(kQuantizedClipSectionFourCC, kQuantizedClipSchemaVersion, payload, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        auto fail = [&](const char* msg) {
            if (outError) *outError = msg;
            return false;
        };

        BinReader r{ payload };
        auto clip = std::make_shared<QuantizedAnimationClip>();
        clip->m_Name = r.Str();
        clip->m_CompatibilitySignature = r.Str();
        clip->m_Duration = r.F32();
        clip->m_TicksPerSecond = r.F32();
        if (!r.Good || clip->m_Duration < 0.0f || !std::isfinite(clip->m_Duration) ||
            clip->m_TicksPerSecond <= 0.0f || !std::isfinite(clip->m_TicksPerSecond)) {
            return fail("Corrupt QCLP header metadata");
        }

        clip->m_RootMotion.Mode = static_cast<RootMotionMode>(r.U32());
        clip->m_RootMotion.LocomotionBone = r.Str();
        clip->m_RootMotion.ExtractTranslationX = (r.U8() != 0u);
        clip->m_RootMotion.ExtractTranslationZ = (r.U8() != 0u);
        clip->m_RootMotion.ExtractYaw = (r.U8() != 0u);
        (void)r.U8();

        const uint32_t eventCount = r.U32();
        if (!r.Good || eventCount > kMaxSerializedCount) return fail("Invalid QCLP event count");
        clip->m_Events.resize(eventCount);
        for (uint32_t i = 0; i < eventCount; ++i) {
            clip->m_Events[i].Id = r.Str();
            clip->m_Events[i].Name = r.Str();
            clip->m_Events[i].Time = r.F32();
            clip->m_Events[i].StringParam = r.Str();
            clip->m_Events[i].FloatParam = r.F32();
            clip->m_Events[i].IntParam = r.I32();
            clip->m_Events[i].JointRef = r.Str();
        }

        const uint32_t markerCount = r.U32();
        if (!r.Good || markerCount > kMaxSerializedCount) return fail("Invalid QCLP sync marker count");
        clip->m_SyncMarkers.resize(markerCount);
        for (uint32_t i = 0; i < markerCount; ++i) {
            clip->m_SyncMarkers[i].Id = r.Str();
            clip->m_SyncMarkers[i].Name = r.Str();
            clip->m_SyncMarkers[i].Time = r.F32();
        }

        const uint32_t curveCount = r.U32();
        if (!r.Good || curveCount > kMaxSerializedCount) return fail("Invalid QCLP float curve count");
        clip->m_Curves.resize(curveCount);
        for (uint32_t i = 0; i < curveCount; ++i) {
            auto& cv = clip->m_Curves[i];
            cv.Id = r.Str();
            cv.Name = r.Str();
            cv.Interpolation = static_cast<AnimationInterpolation>(r.U32());
            const uint32_t keyCount = r.U32();
            if (!r.Good || keyCount > kMaxSerializedCount) return fail("Invalid QCLP curve key count");
            cv.Keys.resize(keyCount);
            const bool cubic = (cv.Interpolation == AnimationInterpolation::CubicSpline);
            for (uint32_t k = 0; k < keyCount; ++k) {
                cv.Keys[k].TimeStamp = r.F32();
                cv.Keys[k].Value = r.F32();
                if (cubic) {
                    cv.Keys[k].InTangent.x = r.F32();
                    cv.Keys[k].OutTangent.x = r.F32();
                }
            }
        }

        const uint32_t channelCount = r.U32();
        if (!r.Good || channelCount > 16384u) return fail("Invalid QCLP channel count");
        clip->m_Channels.resize(channelCount);
        for (uint32_t i = 0; i < channelCount; ++i) {
            auto& ch = clip->m_Channels[i];
            ch.BoneName = r.Str();
            ch.BoneIndex = r.I32();
            ch.Position = DeserializeTrackDesc(r);
            ch.Rotation = DeserializeTrackDesc(r);
            ch.Scale = DeserializeTrackDesc(r);
            if (!r.Good || ch.BoneName.empty()) return fail("Corrupt QCLP channel descriptor");
            clip->m_BoneChannelMap[ch.BoneName] = i;
        }

        const uint32_t blobSize = r.U32();
        if (!r.Good || blobSize > 256u * 1024u * 1024u) return fail("Invalid QCLP blob size");
        r.SkipOrCopy(clip->m_Blob, blobSize);
        if (!r.Good) return fail("Truncated QCLP blob payload");

        for (const auto& ch : clip->m_Channels) {
            const size_t posElem = (ch.Position.Mode == QuantizedTrackMode::QuantizedLinear)
                ? 6u : ((ch.Position.Flags & QTF_CubicTangents) ? 36u : 12u);
            const size_t rotElem = (ch.Rotation.Mode == QuantizedTrackMode::QuantizedLinear)
                ? 6u : ((ch.Rotation.Flags & QTF_CubicTangents) ? 48u : 16u);
            const size_t scaleElem = (ch.Scale.Mode == QuantizedTrackMode::QuantizedLinear)
                ? 6u : ((ch.Scale.Flags & QTF_CubicTangents) ? 36u : 12u);
            if (!ValidateTrackRange(ch.Position, clip->m_Blob.size(), posElem, true) ||
                !ValidateTrackRange(ch.Rotation, clip->m_Blob.size(), rotElem, false) ||
                !ValidateTrackRange(ch.Scale, clip->m_Blob.size(), scaleElem, true)) {
                return fail("Out-of-bounds QCLP track offsets");
            }
        }

        clip->UpdateTelemetryAccounting();
        outClip = std::move(clip);
        return true;
    }

    int QuantizedAnimationClip::FindChannelIndex(const std::string& boneName) const {
        const auto it = m_BoneChannelMap.find(boneName);
        if (it != m_BoneChannelMap.end()) {
            return static_cast<int>(it->second);
        }
        return -1;
    }

    int QuantizedAnimationClip::FindChannelIndex(int boneIndex) const {
        if (boneIndex < 0) return -1;
        for (size_t i = 0; i < m_Channels.size(); ++i) {
            if (m_Channels[i].BoneIndex == boneIndex) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    float QuantizedAnimationClip::WrapTime(float time, bool loop) const {
        if (m_Duration <= 0.0f) return 0.0f;
        if (!loop) return std::clamp(time, 0.0f, m_Duration);
        float wrapped = std::fmod(time, m_Duration);
        if (wrapped < 0.0f) wrapped += m_Duration;
        return wrapped;
    }

    bool QuantizedAnimationClip::Validate(const Skeleton* skeleton, std::vector<std::string>* errors) const {
        bool valid = true;
        auto fail = [&](const std::string& msg) {
            valid = false;
            if (errors) errors->push_back(msg);
        };
        if (m_Duration < 0.0f || !std::isfinite(m_Duration)) fail("Invalid quantized clip duration");
        if (m_TicksPerSecond <= 0.0f || !std::isfinite(m_TicksPerSecond)) fail("Invalid quantized clip TPS");
        std::unordered_set<std::string> seen;
        for (const auto& ch : m_Channels) {
            if (ch.BoneName.empty() || !seen.insert(ch.BoneName).second) {
                fail("Invalid or duplicate quantized channel bone name");
            }
            if (skeleton && skeleton->FindBoneIndex(ch.BoneName) == -1) {
                fail("Quantized channel references bone missing from skeleton: " + ch.BoneName);
            }
        }
        if (!m_RootMotion.Validate(errors)) valid = false;
        return valid;
    }

    void QuantizedAnimationClip::BuildBoneChannelMap(const Skeleton& skeleton, std::vector<int>& outBoneToChannel) const {
        const size_t boneCount = skeleton.GetBoneCount();
        outBoneToChannel.assign(boneCount, -1);
        for (size_t i = 0; i < boneCount; ++i) {
            const Bone& bone = skeleton.GetBones()[i];
            const int byName = FindChannelIndex(bone.Name);
            if (byName >= 0) {
                outBoneToChannel[i] = byName;
            } else if (bone.ID >= 0) {
                outBoneToChannel[i] = FindChannelIndex(bone.ID);
            }
        }
    }

    BoneTransform QuantizedAnimationClip::EvaluateChannelTransform(uint32_t channelIndex,
                                                                   float time,
                                                                   const BoneTransform& bind,
                                                                   ChannelKeyCursor* cursor) const {
        if (channelIndex >= m_Channels.size()) {
            return bind;
        }
        const QuantizedChannelDesc& ch = m_Channels[channelIndex];
        BoneTransform out = bind;
        out.Translation = EvaluateVec3Track(
            ch.Position, m_Blob, time, m_Duration, bind.Translation, cursor ? &cursor->PosKey : nullptr);
        out.Rotation = EvaluateQuatTrack(
            ch.Rotation, m_Blob, time, m_Duration, bind.Rotation, cursor ? &cursor->RotKey : nullptr);
        out.Scale = EvaluateVec3Track(
            ch.Scale, m_Blob, time, m_Duration, bind.Scale, cursor ? &cursor->ScaleKey : nullptr);
        return out;
    }

    bool QuantizedAnimationClip::SamplePosePrebound(float time,
                                                    const Skeleton& skeleton,
                                                    const std::vector<int>& boneToChannel,
                                                    const std::vector<BoneTransform>& bindPose,
                                                    AnimationPose& outPose,
                                                    bool loop,
                                                    ChannelKeyCursor* cursors) const {
        const size_t boneCount = skeleton.GetBoneCount();
        if (!std::isfinite(time) || boneCount == 0u ||
            boneToChannel.size() != boneCount || bindPose.size() != boneCount) {
            return false;
        }
        if (outPose.Transforms.size() != boneCount) {
            outPose.Transforms.resize(boneCount);
        }
        const float animTime = WrapTime(time, loop);
        for (size_t i = 0; i < boneCount; ++i) {
            const int chIdx = boneToChannel[i];
            BoneTransform sampled = bindPose[i];
            if (chIdx >= 0 && static_cast<size_t>(chIdx) < m_Channels.size()) {
                sampled = EvaluateChannelTransform(
                    static_cast<uint32_t>(chIdx), animTime, bindPose[i], cursors ? &cursors[chIdx] : nullptr);
            }
            if (!sampled.IsValid()) return false;
            outPose.Transforms[i] = sampled;
        }
        outPose.BindSkeleton(skeleton);
        return true;
    }

    bool QuantizedAnimationClip::SamplePosePreboundMasked(float time,
                                                          const Skeleton& skeleton,
                                                          const std::vector<int>& boneToChannel,
                                                          const std::vector<BoneTransform>& bindPose,
                                                          const BoneLODPlan& lodPlan,
                                                          AnimationPose& outPose,
                                                          bool loop,
                                                          ChannelKeyCursor* cursors) const {
        const size_t boneCount = skeleton.GetBoneCount();
        if (!std::isfinite(time) || boneCount == 0u ||
            boneToChannel.size() != boneCount || bindPose.size() != boneCount ||
            !lodPlan.IsValidFor(boneCount)) {
            return false;
        }
        if (lodPlan.IsFullSkeleton()) {
            return SamplePosePrebound(time, skeleton, boneToChannel, bindPose, outPose, loop, cursors);
        }
        if (outPose.Transforms.size() != boneCount) {
            outPose.Transforms = bindPose;
        }
        const float animTime = WrapTime(time, loop);
        for (uint32_t b : lodPlan.RetainedOrder) {
            const size_t i = static_cast<size_t>(b);
            const int chIdx = boneToChannel[i];
            BoneTransform sampled = bindPose[i];
            if (chIdx >= 0 && static_cast<size_t>(chIdx) < m_Channels.size()) {
                sampled = EvaluateChannelTransform(
                    static_cast<uint32_t>(chIdx), animTime, bindPose[i], cursors ? &cursors[chIdx] : nullptr);
            }
            if (!sampled.IsValid()) return false;
            outPose.Transforms[i] = sampled;
        }
        outPose.BindSkeleton(skeleton);
        return true;
    }

    void QuantizedAnimationClip::SampleCurves(float time,
                                              bool loop,
                                              std::span<const int32_t> curveToProgramCurve,
                                              CurveKeyCursor* cursors,
                                              float* outProgramCurveValues,
                                              size_t programCurveCount) const {
        if (!outProgramCurveValues || programCurveCount == 0u || m_Curves.empty()) return;
        const float animTime = WrapTime(time, loop);
        const size_t n = std::min(m_Curves.size(), curveToProgramCurve.size());
        for (size_t i = 0; i < n; ++i) {
            const int32_t dstIdx = curveToProgramCurve[i];
            if (dstIdx >= 0 && static_cast<size_t>(dstIdx) < programCurveCount) {
                outProgramCurveValues[static_cast<size_t>(dstIdx)] = cursors
                    ? m_Curves[i].Evaluate(animTime, cursors[i])
                    : m_Curves[i].Evaluate(animTime);
            }
        }
    }

    bool QuantizedAnimationClip::SamplePose(float time,
                                            const Skeleton& skeleton,
                                            AnimationPose& outPose,
                                            bool loop) const {
        if (!std::isfinite(time) || !skeleton.IsValid() || !Validate(&skeleton)) {
            return false;
        }
        const size_t boneCount = skeleton.GetBoneCount();
        AnimationPose result(boneCount);
        const float animTime = WrapTime(time, loop);
        for (size_t i = 0; i < boneCount; ++i) {
            const Bone& bone = skeleton.GetBones()[i];
            BoneTransform bind;
            if (!bone.GetBindTransform(bind)) {
                bind = BoneTransform::FromMatrix(bone.LocalTransform);
            }
            int chIdx = FindChannelIndex(bone.Name);
            if (chIdx < 0 && bone.ID >= 0) {
                chIdx = FindChannelIndex(bone.ID);
            }
            if (chIdx >= 0) {
                result.Transforms[i] = EvaluateChannelTransform(static_cast<uint32_t>(chIdx), animTime, bind);
            } else {
                result.Transforms[i] = bind;
            }
            if (!result.Transforms[i].IsValid()) return false;
        }
        result.BindSkeleton(skeleton);
        outPose = std::move(result);
        return true;
    }

} // namespace Kite
