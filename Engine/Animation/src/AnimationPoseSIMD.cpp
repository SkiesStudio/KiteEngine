#include "AnimationPoseSIMDInternal.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>

#ifdef _MSC_VER
#include <intrin.h>
#include <malloc.h>
#elif defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <cpuid.h>
#endif

namespace Kite {

    namespace {

        std::atomic<int> g_ForcedSIMDMode{ -1 };

        bool DetectHostAVX2Support() noexcept {
#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64) || defined(__i386__)
            int info0[4]{};
            int info1[4]{};
            int info7[4]{};
#ifdef _MSC_VER
            __cpuid(info0, 0);
            if (info0[0] < 7) return false;
            __cpuid(info1, 1);
            // Bit 27 = OSXSAVE, Bit 28 = AVX, Bit 12 = FMA
            const bool hasOSXSAVE = (info1[2] & (1 << 27)) != 0;
            const bool hasAVX = (info1[2] & (1 << 28)) != 0;
            const bool hasFMA = (info1[2] & (1 << 12)) != 0;
            if (!hasOSXSAVE || !hasAVX || !hasFMA) return false;
            const uint64_t xcr0 = _xgetbv(0);
            if ((xcr0 & 0x6ull) != 0x6ull) return false;
            __cpuidex(info7, 7, 0);
            // EBX bit 5 = AVX2
            return (info7[1] & (1 << 5)) != 0;
#else
            unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
            if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx) || eax < 7) return false;
            __get_cpuid(1, &eax, &ebx, &ecx, &edx);
            const bool hasOSXSAVE = (ecx & (1u << 27)) != 0u;
            const bool hasAVX = (ecx & (1u << 28)) != 0u;
            const bool hasFMA = (ecx & (1u << 12)) != 0u;
            if (!hasOSXSAVE || !hasAVX || !hasFMA) return false;
            uint32_t xcrLo = 0, xcrHi = 0;
            __asm__ volatile("xgetbv" : "=a"(xcrLo), "=d"(xcrHi) : "c"(0));
            if ((xcrLo & 0x6u) != 0x6u) return false;
            __get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx);
            return (ebx & (1u << 5)) != 0u;
#endif
#else
            return false;
#endif
        }

        float* AllocAligned32(size_t floatCount) noexcept {
            if (floatCount == 0u) return nullptr;
#ifdef _MSC_VER
            return static_cast<float*>(_aligned_malloc(floatCount * sizeof(float), 32u));
#else
            return static_cast<float*>(std::aligned_alloc(32u, ((floatCount * sizeof(float) + 31u) / 32u) * 32u));
#endif
        }

        void FreeAligned32(float* ptr) noexcept {
            if (!ptr) return;
#ifdef _MSC_VER
            _aligned_free(ptr);
#else
            std::free(ptr);
#endif
        }

        inline __m128 SinHalfPi_SSE2(__m128 x) noexcept {
            const __m128 x2 = _mm_mul_ps(x, x);
            __m128 p = _mm_set1_ps(2.601903e-6f);
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(-1.9807418e-4f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(8.3330251e-3f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(-1.6666657e-1f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(1.0f));
            return _mm_mul_ps(x, p);
        }

        inline __m128 CosHalfPi_SSE2(__m128 x) noexcept {
            const __m128 x2 = _mm_mul_ps(x, x);
            __m128 p = _mm_set1_ps(-2.6051615e-7f);
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(2.47609e-5f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(-1.3888397e-3f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(4.16666418e-2f));
            p = _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(-0.5f));
            return _mm_add_ps(_mm_mul_ps(p, x2), _mm_set1_ps(1.0f));
        }

        inline __m128 Acos01_SSE2(__m128 x) noexcept {
            // A&S 4.4.45 + 1 Newton-Raphson step on cos(theta) - x = 0 -> ~2e-7 rad accuracy across [0, 0.9995].
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 y = _mm_sqrt_ps(_mm_max_ps(_mm_sub_ps(one, x), _mm_setzero_ps()));
            __m128 poly = _mm_set1_ps(-0.0187293f);
            poly = _mm_add_ps(_mm_mul_ps(poly, x), _mm_set1_ps(0.0742610f));
            poly = _mm_add_ps(_mm_mul_ps(poly, x), _mm_set1_ps(-0.2121144f));
            poly = _mm_add_ps(_mm_mul_ps(poly, x), _mm_set1_ps(1.5707288f));
            const __m128 t0 = _mm_mul_ps(poly, y);
            const __m128 c0 = CosHalfPi_SSE2(t0);
            const __m128 s0 = _mm_max_ps(SinHalfPi_SSE2(t0), _mm_set1_ps(1e-5f));
            return _mm_add_ps(t0, _mm_div_ps(_mm_sub_ps(c0, x), s0));
        }

        void BlendPosesSoA_SSE2(const AnimationPoseSoA& a,
                                const AnimationPoseSoA& b,
                                float factor,
                                AnimationPoseSoA& out) noexcept {
            const size_t n = a.GetPaddedCount();
            const __m128 w = _mm_set1_ps(factor);
            const __m128 invW = _mm_set1_ps(1.0f - factor);
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 epsDot = _mm_set1_ps(0.9995f);
            const __m128 epsLen = _mm_set1_ps(1e-12f);
            const __m128 signBit = _mm_set1_ps(-0.0f);

            for (size_t i = 0u; i < n; i += 4u) {
                const __m128 apx = _mm_load_ps(a.PosX + i);
                const __m128 apy = _mm_load_ps(a.PosY + i);
                const __m128 apz = _mm_load_ps(a.PosZ + i);
                const __m128 bpx = _mm_load_ps(b.PosX + i);
                const __m128 bpy = _mm_load_ps(b.PosY + i);
                const __m128 bpz = _mm_load_ps(b.PosZ + i);
                _mm_store_ps(out.PosX + i, _mm_add_ps(_mm_mul_ps(apx, invW), _mm_mul_ps(bpx, w)));
                _mm_store_ps(out.PosY + i, _mm_add_ps(_mm_mul_ps(apy, invW), _mm_mul_ps(bpy, w)));
                _mm_store_ps(out.PosZ + i, _mm_add_ps(_mm_mul_ps(apz, invW), _mm_mul_ps(bpz, w)));

                const __m128 asx = _mm_load_ps(a.ScaleX + i);
                const __m128 asy = _mm_load_ps(a.ScaleY + i);
                const __m128 asz = _mm_load_ps(a.ScaleZ + i);
                const __m128 bsx = _mm_load_ps(b.ScaleX + i);
                const __m128 bsy = _mm_load_ps(b.ScaleY + i);
                const __m128 bsz = _mm_load_ps(b.ScaleZ + i);
                _mm_store_ps(out.ScaleX + i, _mm_add_ps(_mm_mul_ps(asx, invW), _mm_mul_ps(bsx, w)));
                _mm_store_ps(out.ScaleY + i, _mm_add_ps(_mm_mul_ps(asy, invW), _mm_mul_ps(bsy, w)));
                _mm_store_ps(out.ScaleZ + i, _mm_add_ps(_mm_mul_ps(asz, invW), _mm_mul_ps(bsz, w)));

                __m128 ax = _mm_load_ps(a.RotX + i);
                __m128 ay = _mm_load_ps(a.RotY + i);
                __m128 az = _mm_load_ps(a.RotZ + i);
                __m128 aw = _mm_load_ps(a.RotW + i);
                const __m128 aLenSq = _mm_add_ps(_mm_add_ps(_mm_mul_ps(ax, ax), _mm_mul_ps(ay, ay)),
                                                 _mm_add_ps(_mm_mul_ps(az, az), _mm_mul_ps(aw, aw)));
                const __m128 aInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(aLenSq, epsLen)));
                ax = _mm_mul_ps(ax, aInvL); ay = _mm_mul_ps(ay, aInvL); az = _mm_mul_ps(az, aInvL); aw = _mm_mul_ps(aw, aInvL);

                __m128 bx = _mm_load_ps(b.RotX + i);
                __m128 by = _mm_load_ps(b.RotY + i);
                __m128 bz = _mm_load_ps(b.RotZ + i);
                __m128 bw = _mm_load_ps(b.RotW + i);
                const __m128 bLenSq = _mm_add_ps(_mm_add_ps(_mm_mul_ps(bx, bx), _mm_mul_ps(by, by)),
                                                 _mm_add_ps(_mm_mul_ps(bz, bz), _mm_mul_ps(bw, bw)));
                const __m128 bInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(bLenSq, epsLen)));
                bx = _mm_mul_ps(bx, bInvL); by = _mm_mul_ps(by, bInvL); bz = _mm_mul_ps(bz, bInvL); bw = _mm_mul_ps(bw, bInvL);

                const __m128 rawDot = _mm_add_ps(_mm_add_ps(_mm_mul_ps(ax, bx), _mm_mul_ps(ay, by)),
                                                 _mm_add_ps(_mm_mul_ps(az, bz), _mm_mul_ps(aw, bw)));
                const __m128 negMask = _mm_cmplt_ps(rawDot, _mm_setzero_ps());
                const __m128 flipSign = _mm_and_ps(negMask, signBit);
                bx = _mm_xor_ps(bx, flipSign);
                by = _mm_xor_ps(by, flipSign);
                bz = _mm_xor_ps(bz, flipSign);
                bw = _mm_xor_ps(bw, flipSign);
                const __m128 cosTheta = _mm_min_ps(_mm_andnot_ps(signBit, rawDot), one);

                const __m128 useSlerpMask = _mm_cmplt_ps(cosTheta, epsDot);
                const __m128 theta = Acos01_SSE2(cosTheta);
                const __m128 sinTheta = _mm_max_ps(_mm_sqrt_ps(_mm_max_ps(_mm_sub_ps(one, _mm_mul_ps(cosTheta, cosTheta)), _mm_setzero_ps())), _mm_set1_ps(1e-6f));
                const __m128 invSin = _mm_div_ps(one, sinTheta);
                const __m128 coeffASlerp = _mm_mul_ps(SinHalfPi_SSE2(_mm_mul_ps(invW, theta)), invSin);
                const __m128 coeffBSlerp = _mm_mul_ps(SinHalfPi_SSE2(_mm_mul_ps(w, theta)), invSin);

                const __m128 cA = _mm_or_ps(_mm_and_ps(useSlerpMask, coeffASlerp), _mm_andnot_ps(useSlerpMask, invW));
                const __m128 cB = _mm_or_ps(_mm_and_ps(useSlerpMask, coeffBSlerp), _mm_andnot_ps(useSlerpMask, w));

                __m128 ox = _mm_add_ps(_mm_mul_ps(ax, cA), _mm_mul_ps(bx, cB));
                __m128 oy = _mm_add_ps(_mm_mul_ps(ay, cA), _mm_mul_ps(by, cB));
                __m128 oz = _mm_add_ps(_mm_mul_ps(az, cA), _mm_mul_ps(bz, cB));
                __m128 ow = _mm_add_ps(_mm_mul_ps(aw, cA), _mm_mul_ps(bw, cB));
                const __m128 oLenSq = _mm_add_ps(_mm_add_ps(_mm_mul_ps(ox, ox), _mm_mul_ps(oy, oy)),
                                                 _mm_add_ps(_mm_mul_ps(oz, oz), _mm_mul_ps(ow, ow)));
                const __m128 oInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(oLenSq, epsLen)));
                _mm_store_ps(out.RotX + i, _mm_mul_ps(ox, oInvL));
                _mm_store_ps(out.RotY + i, _mm_mul_ps(oy, oInvL));
                _mm_store_ps(out.RotZ + i, _mm_mul_ps(oz, oInvL));
                _mm_store_ps(out.RotW + i, _mm_mul_ps(ow, oInvL));
            }
        }

        inline void TRSToMat4_Scalar(const BoneTransform& bt, glm::mat4& outMat) noexcept {
            const glm::quat q = glm::normalize(bt.Rotation);
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            const float xx = x + x, yy = y + y, zz = z + z;
            const float xxx = x * xx, yyy = y * yy, zzz = z * zz;
            const float xy = x * yy, xz = x * zz, yz = y * zz;
            const float wx = w * xx, wy = w * yy, wz = w * zz;

            const float sx = bt.Scale.x, sy = bt.Scale.y, sz = bt.Scale.z;
            outMat[0] = glm::vec4((1.0f - (yyy + zzz)) * sx, (xy + wz) * sx, (xz - wy) * sx, 0.0f);
            outMat[1] = glm::vec4((xy - wz) * sy, (1.0f - (xxx + zzz)) * sy, (yz + wx) * sy, 0.0f);
            outMat[2] = glm::vec4((xz + wy) * sz, (yz - wx) * sz, (1.0f - (xxx + yyy)) * sz, 0.0f);
            outMat[3] = glm::vec4(bt.Translation.x, bt.Translation.y, bt.Translation.z, 1.0f);
        }

        inline void MulMat4_SSE2(const float* a, const float* b, float* out) noexcept {
            const __m128 a0 = _mm_loadu_ps(a + 0);
            const __m128 a1 = _mm_loadu_ps(a + 4);
            const __m128 a2 = _mm_loadu_ps(a + 8);
            const __m128 a3 = _mm_loadu_ps(a + 12);
            for (int c = 0; c < 4; ++c) {
                const __m128 bc = _mm_loadu_ps(b + c * 4);
                const __m128 b0 = _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(0, 0, 0, 0));
                const __m128 b1 = _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(1, 1, 1, 1));
                const __m128 b2 = _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(2, 2, 2, 2));
                const __m128 b3 = _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(3, 3, 3, 3));
                const __m128 r = _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(a0, b0), _mm_mul_ps(a1, b1)),
                    _mm_add_ps(_mm_mul_ps(a2, b2), _mm_mul_ps(a3, b3)));
                _mm_storeu_ps(out + c * 4, r);
            }
        }

        inline void MulMat4Pack3x4_SSE2(const float* g, const float* ib, PackedBoneMatrix3x4* dst) noexcept {
            const __m128 a0 = _mm_loadu_ps(g + 0);
            const __m128 a1 = _mm_loadu_ps(g + 4);
            const __m128 a2 = _mm_loadu_ps(g + 8);
            const __m128 a3 = _mm_loadu_ps(g + 12);

            auto mulCol = [&](const float* bp) noexcept -> __m128 {
                const __m128 bc = _mm_loadu_ps(bp);
                return _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(a0, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(0, 0, 0, 0))),
                               _mm_mul_ps(a1, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(1, 1, 1, 1)))),
                    _mm_add_ps(_mm_mul_ps(a2, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(2, 2, 2, 2))),
                               _mm_mul_ps(a3, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(3, 3, 3, 3)))));
            };
            __m128 c0 = mulCol(ib + 0);
            __m128 c1 = mulCol(ib + 4);
            __m128 c2 = mulCol(ib + 8);
            __m128 c3 = mulCol(ib + 12);
            _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
            _mm_storeu_ps(&dst->Row0.x, c0);
            _mm_storeu_ps(&dst->Row1.x, c1);
            _mm_storeu_ps(&dst->Row2.x, c2);
        }

    } // namespace

    AnimationPoseSoA::~AnimationPoseSoA() {
        ReleaseStorage();
    }

    AnimationPoseSoA::AnimationPoseSoA(const AnimationPoseSoA& other) {
        if (other.m_BoneCount > 0u) {
            Resize(other.m_BoneCount);
            std::memcpy(m_Storage, other.m_Storage, m_PaddedCount * 10u * sizeof(float));
        }
    }

    AnimationPoseSoA& AnimationPoseSoA::operator=(const AnimationPoseSoA& other) {
        if (this == &other) return *this;
        if (other.m_BoneCount == 0u) {
            Clear();
            return *this;
        }
        Resize(other.m_BoneCount);
        std::memcpy(m_Storage, other.m_Storage, m_PaddedCount * 10u * sizeof(float));
        return *this;
    }

    AnimationPoseSoA::AnimationPoseSoA(AnimationPoseSoA&& other) noexcept
        : PosX(other.PosX), PosY(other.PosY), PosZ(other.PosZ),
          RotX(other.RotX), RotY(other.RotY), RotZ(other.RotZ), RotW(other.RotW),
          ScaleX(other.ScaleX), ScaleY(other.ScaleY), ScaleZ(other.ScaleZ),
          m_Storage(other.m_Storage),
          m_BoneCount(other.m_BoneCount),
          m_PaddedCount(other.m_PaddedCount),
          m_CapacityPadded(other.m_CapacityPadded) {
        other.m_Storage = nullptr;
        other.m_BoneCount = 0u;
        other.m_PaddedCount = 0u;
        other.m_CapacityPadded = 0u;
        other.RebindChannelPointers();
    }

    AnimationPoseSoA& AnimationPoseSoA::operator=(AnimationPoseSoA&& other) noexcept {
        if (this == &other) return *this;
        ReleaseStorage();
        m_Storage = other.m_Storage;
        m_BoneCount = other.m_BoneCount;
        m_PaddedCount = other.m_PaddedCount;
        m_CapacityPadded = other.m_CapacityPadded;
        RebindChannelPointers();
        other.m_Storage = nullptr;
        other.m_BoneCount = 0u;
        other.m_PaddedCount = 0u;
        other.m_CapacityPadded = 0u;
        other.RebindChannelPointers();
        return *this;
    }

    void AnimationPoseSoA::ReleaseStorage() noexcept {
        FreeAligned32(m_Storage);
        m_Storage = nullptr;
        m_BoneCount = 0u;
        m_PaddedCount = 0u;
        m_CapacityPadded = 0u;
        RebindChannelPointers();
    }

    void AnimationPoseSoA::RebindChannelPointers() noexcept {
        if (!m_Storage || m_PaddedCount == 0u) {
            PosX = PosY = PosZ = RotX = RotY = RotZ = RotW = ScaleX = ScaleY = ScaleZ = nullptr;
            return;
        }
        const size_t s = m_PaddedCount;
        PosX = m_Storage + s * 0u;
        PosY = m_Storage + s * 1u;
        PosZ = m_Storage + s * 2u;
        RotX = m_Storage + s * 3u;
        RotY = m_Storage + s * 4u;
        RotZ = m_Storage + s * 5u;
        RotW = m_Storage + s * 6u;
        ScaleX = m_Storage + s * 7u;
        ScaleY = m_Storage + s * 8u;
        ScaleZ = m_Storage + s * 9u;
    }

    void AnimationPoseSoA::Resize(size_t boneCount) {
        if (boneCount == 0u) {
            m_BoneCount = 0u;
            m_PaddedCount = 0u;
            RebindChannelPointers();
            return;
        }
        const size_t padded = ((boneCount + LanePadding - 1u) / LanePadding) * LanePadding;
        if (padded > m_CapacityPadded) {
            FreeAligned32(m_Storage);
            m_Storage = AllocAligned32(padded * 10u);
            m_CapacityPadded = padded;
        }
        m_BoneCount = boneCount;
        m_PaddedCount = padded;
        RebindChannelPointers();
        for (size_t i = boneCount; i < padded; ++i) {
            PosX[i] = PosY[i] = PosZ[i] = 0.0f;
            RotX[i] = RotY[i] = RotZ[i] = 0.0f;
            RotW[i] = 1.0f;
            ScaleX[i] = ScaleY[i] = ScaleZ[i] = 1.0f;
        }
    }

    void AnimationPoseSoA::Clear() noexcept {
        m_BoneCount = 0u;
        m_PaddedCount = 0u;
        RebindChannelPointers();
    }

    void AnimationPoseSoA::PackFromAoS(std::span<const BoneTransform> src) {
        Resize(src.size());
        const size_t n = src.size();
        for (size_t i = 0u; i < n; ++i) {
            PosX[i] = src[i].Translation.x;
            PosY[i] = src[i].Translation.y;
            PosZ[i] = src[i].Translation.z;
            RotX[i] = src[i].Rotation.x;
            RotY[i] = src[i].Rotation.y;
            RotZ[i] = src[i].Rotation.z;
            RotW[i] = src[i].Rotation.w;
            ScaleX[i] = src[i].Scale.x;
            ScaleY[i] = src[i].Scale.y;
            ScaleZ[i] = src[i].Scale.z;
        }
    }

    void AnimationPoseSoA::UnpackToAoS(std::span<BoneTransform> dst) const {
        const size_t n = std::min(m_BoneCount, dst.size());
        for (size_t i = 0u; i < n; ++i) {
            dst[i].Translation = glm::vec3(PosX[i], PosY[i], PosZ[i]);
            dst[i].Rotation = glm::quat(RotW[i], RotX[i], RotY[i], RotZ[i]);
            dst[i].Scale = glm::vec3(ScaleX[i], ScaleY[i], ScaleZ[i]);
        }
    }

    bool IsAVX2SupportedByHost() noexcept {
        static const bool s_HasAVX2 = DetectHostAVX2Support();
        return s_HasAVX2;
    }

    PoseSIMDPath GetActivePoseSIMDPath() noexcept {
        const int forced = g_ForcedSIMDMode.load(std::memory_order_relaxed);
        if (forced == 0) return PoseSIMDPath::Scalar;
        if (forced == 1) return PoseSIMDPath::SSE2;
        if (forced == 2) return IsAVX2SupportedByHost() ? PoseSIMDPath::AVX2 : PoseSIMDPath::SSE2;
        return IsAVX2SupportedByHost() ? PoseSIMDPath::AVX2 : PoseSIMDPath::SSE2;
    }

    void SetForcedPoseSIMDPathForTests(int mode) noexcept {
        g_ForcedSIMDMode.store(mode, std::memory_order_relaxed);
    }

    int GetForcedPoseSIMDPathForTests() noexcept {
        return g_ForcedSIMDMode.load(std::memory_order_relaxed);
    }

    void BlendPosesSoA(const AnimationPoseSoA& a,
                       const AnimationPoseSoA& b,
                       float weight,
                       AnimationPoseSoA& out) noexcept {
        const size_t n = a.GetBoneCount();
        if (n == 0u || b.GetBoneCount() != n) return;
        if (out.GetBoneCount() != n) {
            out.Resize(n);
        }
        const float factor = std::clamp(weight, 0.0f, 1.0f);
        const PoseSIMDPath path = GetActivePoseSIMDPath();

        if (path == PoseSIMDPath::AVX2) {
            Detail::AVX2::BlendPosesSoA_AVX2(
                a.PosX, a.PosY, a.PosZ, a.RotX, a.RotY, a.RotZ, a.RotW, a.ScaleX, a.ScaleY, a.ScaleZ,
                b.PosX, b.PosY, b.PosZ, b.RotX, b.RotY, b.RotZ, b.RotW, b.ScaleX, b.ScaleY, b.ScaleZ,
                out.PosX, out.PosY, out.PosZ, out.RotX, out.RotY, out.RotZ, out.RotW, out.ScaleX, out.ScaleY, out.ScaleZ,
                a.GetPaddedCount(), factor);
            return;
        }
        if (path == PoseSIMDPath::SSE2) {
            BlendPosesSoA_SSE2(a, b, factor, out);
            return;
        }
        for (size_t i = 0u; i < n; ++i) {
            const BoneTransform ta(
                glm::vec3(a.PosX[i], a.PosY[i], a.PosZ[i]),
                glm::quat(a.RotW[i], a.RotX[i], a.RotY[i], a.RotZ[i]),
                glm::vec3(a.ScaleX[i], a.ScaleY[i], a.ScaleZ[i]));
            const BoneTransform tb(
                glm::vec3(b.PosX[i], b.PosY[i], b.PosZ[i]),
                glm::quat(b.RotW[i], b.RotX[i], b.RotY[i], b.RotZ[i]),
                glm::vec3(b.ScaleX[i], b.ScaleY[i], b.ScaleZ[i]));
            const BoneTransform r = BoneTransform::Blend(ta, tb, factor);
            out.PosX[i] = r.Translation.x; out.PosY[i] = r.Translation.y; out.PosZ[i] = r.Translation.z;
            out.RotX[i] = r.Rotation.x; out.RotY[i] = r.Rotation.y; out.RotZ[i] = r.Rotation.z; out.RotW[i] = r.Rotation.w;
            out.ScaleX[i] = r.Scale.x; out.ScaleY[i] = r.Scale.y; out.ScaleZ[i] = r.Scale.z;
        }
    }

    void BlendPosesAoS(const BoneTransform* a,
                       const BoneTransform* b,
                       size_t count,
                       float weight,
                       BoneTransform* out) noexcept {
        if (!a || !b || !out || count == 0u) return;
        const float factor = std::clamp(weight, 0.0f, 1.0f);
        const PoseSIMDPath path = GetActivePoseSIMDPath();

        if (path == PoseSIMDPath::AVX2 && count >= 4u) {
            Detail::AVX2::BlendPosesAoS_AVX2(a, b, count, factor, out);
            return;
        }
        if (path != PoseSIMDPath::Scalar && count >= 4u) {
            size_t i = 0u;
            const __m128 w = _mm_set1_ps(factor);
            const __m128 invW = _mm_set1_ps(1.0f - factor);
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 epsDot = _mm_set1_ps(0.9995f);
            const __m128 epsLen = _mm_set1_ps(1e-12f);
            const __m128 signBit = _mm_set1_ps(-0.0f);

            for (; i + 4u <= count; i += 4u) {
                const float* ap = &a[i].Translation.x;
                const float* bp = &b[i].Translation.x;
                // BoneTransform layout: Trans(3), Rot(xyzw=4), Scale(3) -> 10 floats stride (40 bytes)
                alignas(16) float apx[4], apy[4], apz[4], arx[4], ary[4], arz[4], arw[4], asx[4], asy[4], asz[4];
                alignas(16) float bpx[4], bpy[4], bpz[4], brx[4], bry[4], brz[4], brw[4], bsx[4], bsy[4], bsz[4];
                for (int k = 0; k < 4; ++k) {
                    apx[k] = a[i + k].Translation.x; apy[k] = a[i + k].Translation.y; apz[k] = a[i + k].Translation.z;
                    arx[k] = a[i + k].Rotation.x; ary[k] = a[i + k].Rotation.y; arz[k] = a[i + k].Rotation.z; arw[k] = a[i + k].Rotation.w;
                    asx[k] = a[i + k].Scale.x; asy[k] = a[i + k].Scale.y; asz[k] = a[i + k].Scale.z;
                    bpx[k] = b[i + k].Translation.x; bpy[k] = b[i + k].Translation.y; bpz[k] = b[i + k].Translation.z;
                    brx[k] = b[i + k].Rotation.x; bry[k] = b[i + k].Rotation.y; brz[k] = b[i + k].Rotation.z; brw[k] = b[i + k].Rotation.w;
                    bsx[k] = b[i + k].Scale.x; bsy[k] = b[i + k].Scale.y; bsz[k] = b[i + k].Scale.z;
                }
                (void)ap; (void)bp;
                const __m128 opx = _mm_add_ps(_mm_mul_ps(_mm_load_ps(apx), invW), _mm_mul_ps(_mm_load_ps(bpx), w));
                const __m128 opy = _mm_add_ps(_mm_mul_ps(_mm_load_ps(apy), invW), _mm_mul_ps(_mm_load_ps(bpy), w));
                const __m128 opz = _mm_add_ps(_mm_mul_ps(_mm_load_ps(apz), invW), _mm_mul_ps(_mm_load_ps(bpz), w));
                const __m128 osx = _mm_add_ps(_mm_mul_ps(_mm_load_ps(asx), invW), _mm_mul_ps(_mm_load_ps(bsx), w));
                const __m128 osy = _mm_add_ps(_mm_mul_ps(_mm_load_ps(asy), invW), _mm_mul_ps(_mm_load_ps(bsy), w));
                const __m128 osz = _mm_add_ps(_mm_mul_ps(_mm_load_ps(asz), invW), _mm_mul_ps(_mm_load_ps(bsz), w));

                __m128 ax = _mm_load_ps(arx), ay = _mm_load_ps(ary), az = _mm_load_ps(arz), aw = _mm_load_ps(arw);
                const __m128 aInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(
                    _mm_add_ps(_mm_add_ps(_mm_mul_ps(ax, ax), _mm_mul_ps(ay, ay)),
                               _mm_add_ps(_mm_mul_ps(az, az), _mm_mul_ps(aw, aw))), epsLen)));
                ax = _mm_mul_ps(ax, aInvL); ay = _mm_mul_ps(ay, aInvL); az = _mm_mul_ps(az, aInvL); aw = _mm_mul_ps(aw, aInvL);

                __m128 bx = _mm_load_ps(brx), by = _mm_load_ps(bry), bz = _mm_load_ps(brz), bw = _mm_load_ps(brw);
                const __m128 bInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(
                    _mm_add_ps(_mm_add_ps(_mm_mul_ps(bx, bx), _mm_mul_ps(by, by)),
                               _mm_add_ps(_mm_mul_ps(bz, bz), _mm_mul_ps(bw, bw))), epsLen)));
                bx = _mm_mul_ps(bx, bInvL); by = _mm_mul_ps(by, bInvL); bz = _mm_mul_ps(bz, bInvL); bw = _mm_mul_ps(bw, bInvL);

                const __m128 rawDot = _mm_add_ps(_mm_add_ps(_mm_mul_ps(ax, bx), _mm_mul_ps(ay, by)),
                                                 _mm_add_ps(_mm_mul_ps(az, bz), _mm_mul_ps(aw, bw)));
                const __m128 flipSign = _mm_and_ps(_mm_cmplt_ps(rawDot, _mm_setzero_ps()), signBit);
                bx = _mm_xor_ps(bx, flipSign); by = _mm_xor_ps(by, flipSign);
                bz = _mm_xor_ps(bz, flipSign); bw = _mm_xor_ps(bw, flipSign);
                const __m128 cosTheta = _mm_min_ps(_mm_andnot_ps(signBit, rawDot), one);
                const __m128 useSlerp = _mm_cmplt_ps(cosTheta, epsDot);
                const __m128 theta = Acos01_SSE2(cosTheta);
                const __m128 invSin = _mm_div_ps(one, _mm_max_ps(_mm_sqrt_ps(_mm_max_ps(_mm_sub_ps(one, _mm_mul_ps(cosTheta, cosTheta)), _mm_setzero_ps())), _mm_set1_ps(1e-6f)));
                const __m128 cA = _mm_or_ps(_mm_and_ps(useSlerp, _mm_mul_ps(SinHalfPi_SSE2(_mm_mul_ps(invW, theta)), invSin)), _mm_andnot_ps(useSlerp, invW));
                const __m128 cB = _mm_or_ps(_mm_and_ps(useSlerp, _mm_mul_ps(SinHalfPi_SSE2(_mm_mul_ps(w, theta)), invSin)), _mm_andnot_ps(useSlerp, w));

                __m128 rx = _mm_add_ps(_mm_mul_ps(ax, cA), _mm_mul_ps(bx, cB));
                __m128 ry = _mm_add_ps(_mm_mul_ps(ay, cA), _mm_mul_ps(by, cB));
                __m128 rz = _mm_add_ps(_mm_mul_ps(az, cA), _mm_mul_ps(bz, cB));
                __m128 rw = _mm_add_ps(_mm_mul_ps(aw, cA), _mm_mul_ps(bw, cB));
                const __m128 oInvL = _mm_div_ps(one, _mm_sqrt_ps(_mm_max_ps(
                    _mm_add_ps(_mm_add_ps(_mm_mul_ps(rx, rx), _mm_mul_ps(ry, ry)),
                               _mm_add_ps(_mm_mul_ps(rz, rz), _mm_mul_ps(rw, rw))), epsLen)));
                rx = _mm_mul_ps(rx, oInvL); ry = _mm_mul_ps(ry, oInvL); rz = _mm_mul_ps(rz, oInvL); rw = _mm_mul_ps(rw, oInvL);

                alignas(16) float outPX[4], outPY[4], outPZ[4], outRX[4], outRY[4], outRZ[4], outRW[4], outSX[4], outSY[4], outSZ[4];
                _mm_store_ps(outPX, opx); _mm_store_ps(outPY, opy); _mm_store_ps(outPZ, opz);
                _mm_store_ps(outRX, rx); _mm_store_ps(outRY, ry); _mm_store_ps(outRZ, rz); _mm_store_ps(outRW, rw);
                _mm_store_ps(outSX, osx); _mm_store_ps(outSY, osy); _mm_store_ps(outSZ, osz);
                for (int k = 0; k < 4; ++k) {
                    out[i + k].Translation = glm::vec3(outPX[k], outPY[k], outPZ[k]);
                    out[i + k].Rotation = glm::quat(outRW[k], outRX[k], outRY[k], outRZ[k]);
                    out[i + k].Scale = glm::vec3(outSX[k], outSY[k], outSZ[k]);
                }
            }
            for (; i < count; ++i) {
                out[i] = BoneTransform::Blend(a[i], b[i], factor);
            }
            return;
        }
        for (size_t i = 0u; i < count; ++i) {
            out[i] = BoneTransform::Blend(a[i], b[i], factor);
        }
    }

    void ComputeLinearGlobalMatricesSIMD(const BoneTransform* localTransforms,
                                         const int32_t* parentIndices,
                                         size_t totalBones,
                                         size_t activeBones,
                                         const glm::mat4* bindLocalMatrices,
                                         glm::mat4* outGlobals) noexcept {
        if (!localTransforms || !parentIndices || !outGlobals || totalBones == 0u) return;
        const size_t evalCount = (activeBones == 0u || activeBones > totalBones) ? totalBones : activeBones;
        const PoseSIMDPath path = GetActivePoseSIMDPath();

        if (path == PoseSIMDPath::AVX2 && totalBones >= 8u) {
            Detail::AVX2::ComputeLinearGlobalMatrices_AVX2(
                localTransforms, parentIndices, totalBones, evalCount, bindLocalMatrices, outGlobals);
            return;
        }
        if (path != PoseSIMDPath::Scalar) {
            for (size_t i = 0u; i < evalCount; ++i) {
                glm::mat4 localMat;
                TRSToMat4_Scalar(localTransforms[i], localMat);
                const int32_t pid = parentIndices[i];
                if (pid >= 0 && pid < static_cast<int32_t>(i)) {
                    MulMat4_SSE2(&outGlobals[pid][0][0], &localMat[0][0], &outGlobals[i][0][0]);
                } else {
                    outGlobals[i] = localMat;
                }
            }
            if (bindLocalMatrices) {
                for (size_t i = evalCount; i < totalBones; ++i) {
                    const int32_t pid = parentIndices[i];
                    const glm::mat4& bm = bindLocalMatrices[i];
                    if (pid >= 0 && pid < static_cast<int32_t>(i)) {
                        MulMat4_SSE2(&outGlobals[pid][0][0], &bm[0][0], &outGlobals[i][0][0]);
                    } else {
                        outGlobals[i] = bm;
                    }
                }
            }
            return;
        }

        for (size_t i = 0u; i < evalCount; ++i) {
            const glm::mat4 localMat = localTransforms[i].ToMatrix();
            const int32_t pid = parentIndices[i];
            outGlobals[i] = (pid >= 0 && pid < static_cast<int32_t>(i))
                ? (outGlobals[pid] * localMat)
                : localMat;
        }
        if (bindLocalMatrices) {
            for (size_t i = evalCount; i < totalBones; ++i) {
                const int32_t pid = parentIndices[i];
                outGlobals[i] = (pid >= 0 && pid < static_cast<int32_t>(i))
                    ? (outGlobals[pid] * bindLocalMatrices[i])
                    : bindLocalMatrices[i];
            }
        }
    }

    void ComputeGlobalMatricesWithOrderSIMD(const BoneTransform* localTransforms,
                                            const int32_t* parentIndices,
                                            const size_t* evalOrder,
                                            size_t count,
                                            glm::mat4* outGlobals) noexcept {
        if (!localTransforms || !parentIndices || !evalOrder || !outGlobals || count == 0u) return;
        const PoseSIMDPath path = GetActivePoseSIMDPath();
        if (path == PoseSIMDPath::Scalar) {
            for (size_t idx = 0u; idx < count; ++idx) {
                const size_t i = evalOrder[idx];
                const glm::mat4 localMat = localTransforms[i].ToMatrix();
                const int32_t pid = parentIndices[i];
                outGlobals[i] = (pid >= 0 && pid < static_cast<int32_t>(count))
                    ? (outGlobals[pid] * localMat)
                    : localMat;
            }
            return;
        }
        for (size_t idx = 0u; idx < count; ++idx) {
            const size_t i = evalOrder[idx];
            glm::mat4 localMat;
            TRSToMat4_Scalar(localTransforms[i], localMat);
            const int32_t pid = parentIndices[i];
            if (pid >= 0 && pid < static_cast<int32_t>(count)) {
                MulMat4_SSE2(&outGlobals[pid][0][0], &localMat[0][0], &outGlobals[i][0][0]);
            } else {
                outGlobals[i] = localMat;
            }
        }
    }

    void ComputeSkinningMatricesSIMD(const glm::mat4* globals,
                                     const glm::mat4* invBindMatrices,
                                     size_t count,
                                     glm::mat4* outSkinning) noexcept {
        if (!globals || !invBindMatrices || !outSkinning || count == 0u) return;
        const PoseSIMDPath path = GetActivePoseSIMDPath();
        if (path == PoseSIMDPath::AVX2 && count >= 4u) {
            Detail::AVX2::ComputeSkinningMatrices_AVX2(globals, invBindMatrices, count, outSkinning);
            return;
        }
        if (path != PoseSIMDPath::Scalar) {
            for (size_t i = 0u; i < count; ++i) {
                MulMat4_SSE2(&globals[i][0][0], &invBindMatrices[i][0][0], &outSkinning[i][0][0]);
            }
            return;
        }
        for (size_t i = 0u; i < count; ++i) {
            outSkinning[i] = globals[i] * invBindMatrices[i];
        }
    }

    void ComputePackedSkinningMatricesSIMD(const glm::mat4* globals,
                                           const glm::mat4* invBindMatrices,
                                           size_t count,
                                           PackedBoneMatrix3x4* outPacked) noexcept {
        if (!globals || !invBindMatrices || !outPacked || count == 0u) return;
        const PoseSIMDPath path = GetActivePoseSIMDPath();
        if (path == PoseSIMDPath::AVX2 && count >= 4u) {
            Detail::AVX2::ComputePackedSkinningMatrices_AVX2(globals, invBindMatrices, count, outPacked);
            return;
        }
        if (path != PoseSIMDPath::Scalar) {
            for (size_t i = 0u; i < count; ++i) {
                MulMat4Pack3x4_SSE2(&globals[i][0][0], &invBindMatrices[i][0][0], &outPacked[i]);
            }
            return;
        }
        for (size_t i = 0u; i < count; ++i) {
            const glm::mat4 m = globals[i] * invBindMatrices[i];
            outPacked[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
            outPacked[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
            outPacked[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        }
    }

    void ComputeLinearFKAndSkinningPackedSIMD(const BoneTransform* localTransforms,
                                              const int32_t* parentIndices,
                                              const glm::mat4* invBindMatrices,
                                              size_t totalBones,
                                              size_t activeBones,
                                              const glm::mat4* bindLocalMatrices,
                                              glm::mat4* outGlobals,
                                              PackedBoneMatrix3x4* outPackedSkinning) noexcept {
        if (!localTransforms || !parentIndices || !invBindMatrices || !outGlobals || !outPackedSkinning || totalBones == 0u) return;
        const size_t packCount = (activeBones == 0u || activeBones > totalBones) ? totalBones : activeBones;
        const PoseSIMDPath path = GetActivePoseSIMDPath();

        if (path == PoseSIMDPath::AVX2 && totalBones >= 8u) {
            Detail::AVX2::ComputeLinearFKAndSkinningPacked_AVX2(
                localTransforms, parentIndices, invBindMatrices, totalBones, packCount, bindLocalMatrices,
                outGlobals, outPackedSkinning);
            return;
        }
        ComputeLinearGlobalMatricesSIMD(localTransforms, parentIndices, totalBones, packCount, bindLocalMatrices, outGlobals);
        ComputePackedSkinningMatricesSIMD(outGlobals, invBindMatrices, packCount, outPackedSkinning);
    }

    void ComputeLinearFKSoAAndSkinningPackedSIMD(const AnimationPoseSoA& poseSoA,
                                                 const int32_t* parentIndices,
                                                 const glm::mat4* invBindMatrices,
                                                 size_t totalBones,
                                                 size_t activeBones,
                                                 const glm::mat4* bindLocalMatrices,
                                                 glm::mat4* outGlobals,
                                                 PackedBoneMatrix3x4* outPackedSkinning) noexcept {
        if (poseSoA.GetBoneCount() != totalBones || !parentIndices || !invBindMatrices ||
            !outGlobals || !outPackedSkinning || totalBones == 0u) return;
        const size_t packCount = (activeBones == 0u || activeBones > totalBones) ? totalBones : activeBones;
        const PoseSIMDPath path = GetActivePoseSIMDPath();

        if (path == PoseSIMDPath::AVX2 && totalBones >= 8u) {
            Detail::AVX2::ComputeLinearFKSoAAndSkinningPacked_AVX2(
                poseSoA, parentIndices, invBindMatrices, totalBones, packCount, bindLocalMatrices,
                outGlobals, outPackedSkinning);
            return;
        }
        if (path == PoseSIMDPath::Scalar) {
            for (size_t i = 0u; i < packCount; ++i) {
                const BoneTransform bt(
                    glm::vec3(poseSoA.PosX[i], poseSoA.PosY[i], poseSoA.PosZ[i]),
                    glm::quat(poseSoA.RotW[i], poseSoA.RotX[i], poseSoA.RotY[i], poseSoA.RotZ[i]),
                    glm::vec3(poseSoA.ScaleX[i], poseSoA.ScaleY[i], poseSoA.ScaleZ[i]));
                const glm::mat4 localMat = bt.ToMatrix();
                const int32_t pid = parentIndices[i];
                outGlobals[i] = (pid >= 0 && pid < static_cast<int32_t>(i)) ? (outGlobals[pid] * localMat) : localMat;
                const glm::mat4 m = outGlobals[i] * invBindMatrices[i];
                outPackedSkinning[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
                outPackedSkinning[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
                outPackedSkinning[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
            }
            if (bindLocalMatrices) {
                for (size_t i = packCount; i < totalBones; ++i) {
                    const int32_t pid = parentIndices[i];
                    outGlobals[i] = (pid >= 0 && pid < static_cast<int32_t>(i))
                        ? (outGlobals[pid] * bindLocalMatrices[i])
                        : bindLocalMatrices[i];
                }
            }
            return;
        }
        for (size_t i = 0u; i < packCount; ++i) {
            const BoneTransform bt(
                glm::vec3(poseSoA.PosX[i], poseSoA.PosY[i], poseSoA.PosZ[i]),
                glm::quat(poseSoA.RotW[i], poseSoA.RotX[i], poseSoA.RotY[i], poseSoA.RotZ[i]),
                glm::vec3(poseSoA.ScaleX[i], poseSoA.ScaleY[i], poseSoA.ScaleZ[i]));
            glm::mat4 localMat;
            TRSToMat4_Scalar(bt, localMat);
            const int32_t pid = parentIndices[i];
            if (pid >= 0 && pid < static_cast<int32_t>(i)) {
                MulMat4_SSE2(&outGlobals[pid][0][0], &localMat[0][0], &outGlobals[i][0][0]);
            } else {
                outGlobals[i] = localMat;
            }
            MulMat4Pack3x4_SSE2(&outGlobals[i][0][0], &invBindMatrices[i][0][0], &outPackedSkinning[i]);
        }
        if (bindLocalMatrices) {
            for (size_t i = packCount; i < totalBones; ++i) {
                const int32_t pid = parentIndices[i];
                if (pid >= 0 && pid < static_cast<int32_t>(i)) {
                    MulMat4_SSE2(&outGlobals[pid][0][0], &bindLocalMatrices[i][0][0], &outGlobals[i][0][0]);
                } else {
                    outGlobals[i] = bindLocalMatrices[i];
                }
            }
        }
    }

} // namespace Kite
