#include "AnimationPoseSIMDInternal.hpp"

#include <Kite/Skeleton.hpp>
#include <algorithm>
#include <immintrin.h>

namespace Kite::Detail::AVX2 {

    namespace {

        inline __m256 SinHalfPi_AVX2(__m256 x) noexcept {
            const __m256 x2 = _mm256_mul_ps(x, x);
            __m256 p = _mm256_set1_ps(2.601903e-6f);
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(-1.9807418e-4f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(8.3330251e-3f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(-1.6666657e-1f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(1.0f));
            return _mm256_mul_ps(x, p);
        }

        inline __m256 CosHalfPi_AVX2(__m256 x) noexcept {
            const __m256 x2 = _mm256_mul_ps(x, x);
            __m256 p = _mm256_set1_ps(-2.6051615e-7f);
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(2.47609e-5f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(-1.3888397e-3f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(4.16666418e-2f));
            p = _mm256_fmadd_ps(p, x2, _mm256_set1_ps(-0.5f));
            return _mm256_fmadd_ps(p, x2, _mm256_set1_ps(1.0f));
        }

        inline __m256 Acos01_AVX2(__m256 x) noexcept {
            const __m256 one = _mm256_set1_ps(1.0f);
            const __m256 y = _mm256_sqrt_ps(_mm256_max_ps(_mm256_sub_ps(one, x), _mm256_setzero_ps()));
            __m256 poly = _mm256_set1_ps(-0.0187293f);
            poly = _mm256_fmadd_ps(poly, x, _mm256_set1_ps(0.0742610f));
            poly = _mm256_fmadd_ps(poly, x, _mm256_set1_ps(-0.2121144f));
            poly = _mm256_fmadd_ps(poly, x, _mm256_set1_ps(1.5707288f));
            const __m256 t0 = _mm256_mul_ps(poly, y);
            const __m256 c0 = CosHalfPi_AVX2(t0);
            const __m256 s0 = _mm256_max_ps(SinHalfPi_AVX2(t0), _mm256_set1_ps(1e-5f));
            return _mm256_add_ps(t0, _mm256_div_ps(_mm256_sub_ps(c0, x), s0));
        }

        inline void Blend8_AVX2(__m256& ax, __m256& ay, __m256& az, __m256& aw,
                                __m256& bx, __m256& by, __m256& bz, __m256& bw,
                                __m256 w, __m256 invW,
                                __m256& ox, __m256& oy, __m256& oz, __m256& ow) noexcept {
            const __m256 one = _mm256_set1_ps(1.0f);
            const __m256 epsDot = _mm256_set1_ps(0.9995f);
            const __m256 epsLen = _mm256_set1_ps(1e-12f);
            const __m256 signBit = _mm256_set1_ps(-0.0f);

            const __m256 aLenSq = _mm256_fmadd_ps(ax, ax, _mm256_fmadd_ps(ay, ay, _mm256_fmadd_ps(az, az, _mm256_mul_ps(aw, aw))));
            const __m256 aInvL = _mm256_div_ps(one, _mm256_sqrt_ps(_mm256_max_ps(aLenSq, epsLen)));
            ax = _mm256_mul_ps(ax, aInvL); ay = _mm256_mul_ps(ay, aInvL);
            az = _mm256_mul_ps(az, aInvL); aw = _mm256_mul_ps(aw, aInvL);

            const __m256 bLenSq = _mm256_fmadd_ps(bx, bx, _mm256_fmadd_ps(by, by, _mm256_fmadd_ps(bz, bz, _mm256_mul_ps(bw, bw))));
            const __m256 bInvL = _mm256_div_ps(one, _mm256_sqrt_ps(_mm256_max_ps(bLenSq, epsLen)));
            bx = _mm256_mul_ps(bx, bInvL); by = _mm256_mul_ps(by, bInvL);
            bz = _mm256_mul_ps(bz, bInvL); bw = _mm256_mul_ps(bw, bInvL);

            const __m256 rawDot = _mm256_fmadd_ps(ax, bx, _mm256_fmadd_ps(ay, by, _mm256_fmadd_ps(az, bz, _mm256_mul_ps(aw, bw))));
            const __m256 negMask = _mm256_cmp_ps(rawDot, _mm256_setzero_ps(), _CMP_LT_OQ);
            const __m256 flip = _mm256_and_ps(negMask, signBit);
            bx = _mm256_xor_ps(bx, flip); by = _mm256_xor_ps(by, flip);
            bz = _mm256_xor_ps(bz, flip); bw = _mm256_xor_ps(bw, flip);

            const __m256 cosTheta = _mm256_min_ps(_mm256_andnot_ps(signBit, rawDot), one);
            const __m256 useSlerp = _mm256_cmp_ps(cosTheta, epsDot, _CMP_LT_OQ);

            const __m256 theta = Acos01_AVX2(cosTheta);
            const __m256 sinTheta = _mm256_max_ps(
                _mm256_sqrt_ps(_mm256_max_ps(_mm256_fnmadd_ps(cosTheta, cosTheta, one), _mm256_setzero_ps())),
                _mm256_set1_ps(1e-6f));
            const __m256 invSin = _mm256_div_ps(one, sinTheta);
            const __m256 cASlerp = _mm256_mul_ps(SinHalfPi_AVX2(_mm256_mul_ps(invW, theta)), invSin);
            const __m256 cBSlerp = _mm256_mul_ps(SinHalfPi_AVX2(_mm256_mul_ps(w, theta)), invSin);

            const __m256 cA = _mm256_blendv_ps(invW, cASlerp, useSlerp);
            const __m256 cB = _mm256_blendv_ps(w, cBSlerp, useSlerp);

            ox = _mm256_fmadd_ps(ax, cA, _mm256_mul_ps(bx, cB));
            oy = _mm256_fmadd_ps(ay, cA, _mm256_mul_ps(by, cB));
            oz = _mm256_fmadd_ps(az, cA, _mm256_mul_ps(bz, cB));
            ow = _mm256_fmadd_ps(aw, cA, _mm256_mul_ps(bw, cB));
            const __m256 oLenSq = _mm256_fmadd_ps(ox, ox, _mm256_fmadd_ps(oy, oy, _mm256_fmadd_ps(oz, oz, _mm256_mul_ps(ow, ow))));
            const __m256 oInvL = _mm256_div_ps(one, _mm256_sqrt_ps(_mm256_max_ps(oLenSq, epsLen)));
            ox = _mm256_mul_ps(ox, oInvL); oy = _mm256_mul_ps(oy, oInvL);
            oz = _mm256_mul_ps(oz, oInvL); ow = _mm256_mul_ps(ow, oInvL);
        }

        // Convert 8 SoA TRS transforms directly to 8 AoS glm::mat4 local matrices using 8-wide AVX2/FMA.
        inline void TRSToMat4_8Wide_AVX2(const float* px, const float* py, const float* pz,
                                         const float* rx, const float* ry, const float* rz, const float* rw,
                                         const float* sx, const float* sy, const float* sz,
                                         glm::mat4* dstMats) noexcept {
            const __m256 one = _mm256_set1_ps(1.0f);
            const __m256 zero = _mm256_setzero_ps();
            const __m256 epsLen = _mm256_set1_ps(1e-12f);

            __m256 qx = _mm256_load_ps(rx);
            __m256 qy = _mm256_load_ps(ry);
            __m256 qz = _mm256_load_ps(rz);
            __m256 qw = _mm256_load_ps(rw);
            const __m256 qInvL = _mm256_div_ps(one, _mm256_sqrt_ps(_mm256_max_ps(
                _mm256_fmadd_ps(qx, qx, _mm256_fmadd_ps(qy, qy, _mm256_fmadd_ps(qz, qz, _mm256_mul_ps(qw, qw)))),
                epsLen)));
            qx = _mm256_mul_ps(qx, qInvL);
            qy = _mm256_mul_ps(qy, qInvL);
            qz = _mm256_mul_ps(qz, qInvL);
            qw = _mm256_mul_ps(qw, qInvL);

            const __m256 xx = _mm256_add_ps(qx, qx);
            const __m256 yy = _mm256_add_ps(qy, qy);
            const __m256 zz = _mm256_add_ps(qz, qz);
            const __m256 xxx = _mm256_mul_ps(qx, xx);
            const __m256 yyy = _mm256_mul_ps(qy, yy);
            const __m256 zzz = _mm256_mul_ps(qz, zz);
            const __m256 xy = _mm256_mul_ps(qx, yy);
            const __m256 xz = _mm256_mul_ps(qx, zz);
            const __m256 yz = _mm256_mul_ps(qy, zz);
            const __m256 wx = _mm256_mul_ps(qw, xx);
            const __m256 wy = _mm256_mul_ps(qw, yy);
            const __m256 wz = _mm256_mul_ps(qw, zz);

            const __m256 vsx = _mm256_load_ps(sx);
            const __m256 vsy = _mm256_load_ps(sy);
            const __m256 vsz = _mm256_load_ps(sz);

            const __m256 m00 = _mm256_mul_ps(_mm256_sub_ps(one, _mm256_add_ps(yyy, zzz)), vsx);
            const __m256 m01 = _mm256_mul_ps(_mm256_add_ps(xy, wz), vsx);
            const __m256 m02 = _mm256_mul_ps(_mm256_sub_ps(xz, wy), vsx);

            const __m256 m10 = _mm256_mul_ps(_mm256_sub_ps(xy, wz), vsy);
            const __m256 m11 = _mm256_mul_ps(_mm256_sub_ps(one, _mm256_add_ps(xxx, zzz)), vsy);
            const __m256 m12 = _mm256_mul_ps(_mm256_add_ps(yz, wx), vsy);

            const __m256 m20 = _mm256_mul_ps(_mm256_add_ps(xz, wy), vsz);
            const __m256 m21 = _mm256_mul_ps(_mm256_sub_ps(yz, wx), vsz);
            const __m256 m22 = _mm256_mul_ps(_mm256_sub_ps(one, _mm256_add_ps(xxx, yyy)), vsz);

            const __m256 tx = _mm256_load_ps(px);
            const __m256 ty = _mm256_load_ps(py);
            const __m256 tz = _mm256_load_ps(pz);

            // Transpose each column vec4 from 8-wide SoA to AoS mat4 storage.
            auto storeCol = [](__m256 c0, __m256 c1, __m256 c2, __m256 c3, float* dstBase, int colOffset) noexcept {
                const __m256 t0 = _mm256_unpacklo_ps(c0, c1);
                const __m256 t1 = _mm256_unpackhi_ps(c0, c1);
                const __m256 t2 = _mm256_unpacklo_ps(c2, c3);
                const __m256 t3 = _mm256_unpackhi_ps(c2, c3);
                const __m256 r0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
                const __m256 r1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
                const __m256 r2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
                const __m256 r3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
                _mm_storeu_ps(dstBase + 0 * 16 + colOffset, _mm256_castps256_ps128(r0));
                _mm_storeu_ps(dstBase + 1 * 16 + colOffset, _mm256_castps256_ps128(r1));
                _mm_storeu_ps(dstBase + 2 * 16 + colOffset, _mm256_castps256_ps128(r2));
                _mm_storeu_ps(dstBase + 3 * 16 + colOffset, _mm256_castps256_ps128(r3));
                _mm_storeu_ps(dstBase + 4 * 16 + colOffset, _mm256_extractf128_ps(r0, 1));
                _mm_storeu_ps(dstBase + 5 * 16 + colOffset, _mm256_extractf128_ps(r1, 1));
                _mm_storeu_ps(dstBase + 6 * 16 + colOffset, _mm256_extractf128_ps(r2, 1));
                _mm_storeu_ps(dstBase + 7 * 16 + colOffset, _mm256_extractf128_ps(r3, 1));
            };

            float* dstBase = &dstMats[0][0][0];
            storeCol(m00, m01, m02, zero, dstBase, 0);
            storeCol(m10, m11, m12, zero, dstBase, 4);
            storeCol(m20, m21, m22, zero, dstBase, 8);
            storeCol(tx, ty, tz, one, dstBase, 12);
        }

        inline void MulMat4_FMA(const float* a, const float* b, float* out) noexcept {
            const __m128 a0 = _mm_loadu_ps(a + 0);
            const __m128 a1 = _mm_loadu_ps(a + 4);
            const __m128 a2 = _mm_loadu_ps(a + 8);
            const __m128 a3 = _mm_loadu_ps(a + 12);
            for (int c = 0; c < 4; ++c) {
                const __m128 bc = _mm_loadu_ps(b + c * 4);
                __m128 r = _mm_mul_ps(a3, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(3, 3, 3, 3)));
                r = _mm_fmadd_ps(a2, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(2, 2, 2, 2)), r);
                r = _mm_fmadd_ps(a1, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(1, 1, 1, 1)), r);
                r = _mm_fmadd_ps(a0, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(0, 0, 0, 0)), r);
                _mm_storeu_ps(out + c * 4, r);
            }
        }

        inline void MulMat4Pack3x4_FMA(const float* g, const float* ib, PackedBoneMatrix3x4* dst) noexcept {
            const __m128 a0 = _mm_loadu_ps(g + 0);
            const __m128 a1 = _mm_loadu_ps(g + 4);
            const __m128 a2 = _mm_loadu_ps(g + 8);
            const __m128 a3 = _mm_loadu_ps(g + 12);
            auto mulCol = [&](const float* bp) noexcept -> __m128 {
                const __m128 bc = _mm_loadu_ps(bp);
                __m128 r = _mm_mul_ps(a3, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(3, 3, 3, 3)));
                r = _mm_fmadd_ps(a2, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(2, 2, 2, 2)), r);
                r = _mm_fmadd_ps(a1, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(1, 1, 1, 1)), r);
                return _mm_fmadd_ps(a0, _mm_shuffle_ps(bc, bc, _MM_SHUFFLE(0, 0, 0, 0)), r);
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

    void BlendPosesSoA_AVX2(const float* aPosX, const float* aPosY, const float* aPosZ,
                            const float* aRotX, const float* aRotY, const float* aRotZ, const float* aRotW,
                            const float* aScaleX, const float* aScaleY, const float* aScaleZ,
                            const float* bPosX, const float* bPosY, const float* bPosZ,
                            const float* bRotX, const float* bRotY, const float* bRotZ, const float* bRotW,
                            const float* bScaleX, const float* bScaleY, const float* bScaleZ,
                            float* oPosX, float* oPosY, float* oPosZ,
                            float* oRotX, float* oRotY, float* oRotZ, float* oRotW,
                            float* oScaleX, float* oScaleY, float* oScaleZ,
                            size_t paddedCount,
                            float factor) noexcept {
        const __m256 w = _mm256_set1_ps(factor);
        const __m256 invW = _mm256_set1_ps(1.0f - factor);

        for (size_t i = 0u; i < paddedCount; i += 8u) {
            const __m256 apx = _mm256_load_ps(aPosX + i);
            const __m256 apy = _mm256_load_ps(aPosY + i);
            const __m256 apz = _mm256_load_ps(aPosZ + i);
            _mm256_store_ps(oPosX + i, _mm256_fmadd_ps(_mm256_load_ps(bPosX + i), w, _mm256_mul_ps(apx, invW)));
            _mm256_store_ps(oPosY + i, _mm256_fmadd_ps(_mm256_load_ps(bPosY + i), w, _mm256_mul_ps(apy, invW)));
            _mm256_store_ps(oPosZ + i, _mm256_fmadd_ps(_mm256_load_ps(bPosZ + i), w, _mm256_mul_ps(apz, invW)));

            const __m256 asx = _mm256_load_ps(aScaleX + i);
            const __m256 asy = _mm256_load_ps(aScaleY + i);
            const __m256 asz = _mm256_load_ps(aScaleZ + i);
            _mm256_store_ps(oScaleX + i, _mm256_fmadd_ps(_mm256_load_ps(bScaleX + i), w, _mm256_mul_ps(asx, invW)));
            _mm256_store_ps(oScaleY + i, _mm256_fmadd_ps(_mm256_load_ps(bScaleY + i), w, _mm256_mul_ps(asy, invW)));
            _mm256_store_ps(oScaleZ + i, _mm256_fmadd_ps(_mm256_load_ps(bScaleZ + i), w, _mm256_mul_ps(asz, invW)));

            __m256 ax = _mm256_load_ps(aRotX + i);
            __m256 ay = _mm256_load_ps(aRotY + i);
            __m256 az = _mm256_load_ps(aRotZ + i);
            __m256 aw = _mm256_load_ps(aRotW + i);
            __m256 bx = _mm256_load_ps(bRotX + i);
            __m256 by = _mm256_load_ps(bRotY + i);
            __m256 bz = _mm256_load_ps(bRotZ + i);
            __m256 bw = _mm256_load_ps(bRotW + i);
            __m256 ox, oy, oz, ow;
            Blend8_AVX2(ax, ay, az, aw, bx, by, bz, bw, w, invW, ox, oy, oz, ow);
            _mm256_store_ps(oRotX + i, ox);
            _mm256_store_ps(oRotY + i, oy);
            _mm256_store_ps(oRotZ + i, oz);
            _mm256_store_ps(oRotW + i, ow);
        }
    }

    void BlendPosesAoS_AVX2(const BoneTransform* a,
                            const BoneTransform* b,
                            size_t count,
                            float factor,
                            BoneTransform* out) noexcept {
        const __m256 w = _mm256_set1_ps(factor);
        const __m256 invW = _mm256_set1_ps(1.0f - factor);
        size_t i = 0u;
        for (; i + 8u <= count; i += 8u) {
            alignas(32) float apx[8], apy[8], apz[8], arx[8], ary[8], arz[8], arw[8], asx[8], asy[8], asz[8];
            alignas(32) float bpx[8], bpy[8], bpz[8], brx[8], bry[8], brz[8], brw[8], bsx[8], bsy[8], bsz[8];
            for (int k = 0; k < 8; ++k) {
                apx[k] = a[i + k].Translation.x; apy[k] = a[i + k].Translation.y; apz[k] = a[i + k].Translation.z;
                arx[k] = a[i + k].Rotation.x; ary[k] = a[i + k].Rotation.y; arz[k] = a[i + k].Rotation.z; arw[k] = a[i + k].Rotation.w;
                asx[k] = a[i + k].Scale.x; asy[k] = a[i + k].Scale.y; asz[k] = a[i + k].Scale.z;
                bpx[k] = b[i + k].Translation.x; bpy[k] = b[i + k].Translation.y; bpz[k] = b[i + k].Translation.z;
                brx[k] = b[i + k].Rotation.x; bry[k] = b[i + k].Rotation.y; brz[k] = b[i + k].Rotation.z; brw[k] = b[i + k].Rotation.w;
                bsx[k] = b[i + k].Scale.x; bsy[k] = b[i + k].Scale.y; bsz[k] = b[i + k].Scale.z;
            }
            const __m256 opx = _mm256_fmadd_ps(_mm256_load_ps(bpx), w, _mm256_mul_ps(_mm256_load_ps(apx), invW));
            const __m256 opy = _mm256_fmadd_ps(_mm256_load_ps(bpy), w, _mm256_mul_ps(_mm256_load_ps(apy), invW));
            const __m256 opz = _mm256_fmadd_ps(_mm256_load_ps(bpz), w, _mm256_mul_ps(_mm256_load_ps(apz), invW));
            const __m256 osx = _mm256_fmadd_ps(_mm256_load_ps(bsx), w, _mm256_mul_ps(_mm256_load_ps(asx), invW));
            const __m256 osy = _mm256_fmadd_ps(_mm256_load_ps(bsy), w, _mm256_mul_ps(_mm256_load_ps(asy), invW));
            const __m256 osz = _mm256_fmadd_ps(_mm256_load_ps(bsz), w, _mm256_mul_ps(_mm256_load_ps(asz), invW));

            __m256 ax = _mm256_load_ps(arx), ay = _mm256_load_ps(ary), az = _mm256_load_ps(arz), aw = _mm256_load_ps(arw);
            __m256 bx = _mm256_load_ps(brx), by = _mm256_load_ps(bry), bz = _mm256_load_ps(brz), bw = _mm256_load_ps(brw);
            __m256 ox, oy, oz, ow;
            Blend8_AVX2(ax, ay, az, aw, bx, by, bz, bw, w, invW, ox, oy, oz, ow);

            alignas(32) float rPX[8], rPY[8], rPZ[8], rRX[8], rRY[8], rRZ[8], rRW[8], rSX[8], rSY[8], rSZ[8];
            _mm256_store_ps(rPX, opx); _mm256_store_ps(rPY, opy); _mm256_store_ps(rPZ, opz);
            _mm256_store_ps(rRX, ox); _mm256_store_ps(rRY, oy); _mm256_store_ps(rRZ, oz); _mm256_store_ps(rRW, ow);
            _mm256_store_ps(rSX, osx); _mm256_store_ps(rSY, osy); _mm256_store_ps(rSZ, osz);
            for (int k = 0; k < 8; ++k) {
                out[i + k].Translation = glm::vec3(rPX[k], rPY[k], rPZ[k]);
                out[i + k].Rotation = glm::quat(rRW[k], rRX[k], rRY[k], rRZ[k]);
                out[i + k].Scale = glm::vec3(rSX[k], rSY[k], rSZ[k]);
            }
        }
        for (; i < count; ++i) {
            out[i] = BoneTransform::Blend(a[i], b[i], factor);
        }
    }

    void ComputeLinearGlobalMatrices_AVX2(const BoneTransform* localTransforms,
                                         const int32_t* parentIndices,
                                         size_t totalBones,
                                         size_t activeBones,
                                         const glm::mat4* bindLocalMatrices,
                                         glm::mat4* outGlobals) noexcept {
        alignas(32) glm::mat4 localStack[Skeleton::MaxSupportedJoints];
        const size_t n = std::min(activeBones, Skeleton::MaxSupportedJoints);

        size_t i = 0u;
        for (; i + 8u <= n; i += 8u) {
            alignas(32) float px[8], py[8], pz[8], rx[8], ry[8], rz[8], rw[8], sx[8], sy[8], sz[8];
            for (int k = 0; k < 8; ++k) {
                px[k] = localTransforms[i + k].Translation.x; py[k] = localTransforms[i + k].Translation.y; pz[k] = localTransforms[i + k].Translation.z;
                rx[k] = localTransforms[i + k].Rotation.x; ry[k] = localTransforms[i + k].Rotation.y; rz[k] = localTransforms[i + k].Rotation.z; rw[k] = localTransforms[i + k].Rotation.w;
                sx[k] = localTransforms[i + k].Scale.x; sy[k] = localTransforms[i + k].Scale.y; sz[k] = localTransforms[i + k].Scale.z;
            }
            TRSToMat4_8Wide_AVX2(px, py, pz, rx, ry, rz, rw, sx, sy, sz, localStack + i);
        }
        for (; i < n; ++i) {
            const glm::quat q = glm::normalize(localTransforms[i].Rotation);
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            const float xx = x + x, yy = y + y, zz = z + z;
            const float xxx = x * xx, yyy = y * yy, zzz = z * zz;
            const float xy = x * yy, xz = x * zz, yz = y * zz;
            const float wx = w * xx, wy = w * yy, wz = w * zz;
            const float sx = localTransforms[i].Scale.x, sy = localTransforms[i].Scale.y, sz = localTransforms[i].Scale.z;
            localStack[i][0] = glm::vec4((1.0f - (yyy + zzz)) * sx, (xy + wz) * sx, (xz - wy) * sx, 0.0f);
            localStack[i][1] = glm::vec4((xy - wz) * sy, (1.0f - (xxx + zzz)) * sy, (yz + wx) * sy, 0.0f);
            localStack[i][2] = glm::vec4((xz + wy) * sz, (yz - wx) * sz, (1.0f - (xxx + yyy)) * sz, 0.0f);
            localStack[i][3] = glm::vec4(localTransforms[i].Translation.x, localTransforms[i].Translation.y, localTransforms[i].Translation.z, 1.0f);
        }

        for (size_t b = 0u; b < n; ++b) {
            const int32_t pid = parentIndices[b];
            if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                MulMat4_FMA(&outGlobals[pid][0][0], &localStack[b][0][0], &outGlobals[b][0][0]);
            } else {
                outGlobals[b] = localStack[b];
            }
        }
        if (bindLocalMatrices) {
            for (size_t b = n; b < totalBones; ++b) {
                const int32_t pid = parentIndices[b];
                if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                    MulMat4_FMA(&outGlobals[pid][0][0], &bindLocalMatrices[b][0][0], &outGlobals[b][0][0]);
                } else {
                    outGlobals[b] = bindLocalMatrices[b];
                }
            }
        }
    }

    void ComputeSkinningMatrices_AVX2(const glm::mat4* globals,
                                     const glm::mat4* invBindMatrices,
                                     size_t count,
                                     glm::mat4* outSkinning) noexcept {
        for (size_t i = 0u; i < count; ++i) {
            MulMat4_FMA(&globals[i][0][0], &invBindMatrices[i][0][0], &outSkinning[i][0][0]);
        }
    }

    void ComputePackedSkinningMatrices_AVX2(const glm::mat4* globals,
                                           const glm::mat4* invBindMatrices,
                                           size_t count,
                                           PackedBoneMatrix3x4* outPacked) noexcept {
        for (size_t i = 0u; i < count; ++i) {
            MulMat4Pack3x4_FMA(&globals[i][0][0], &invBindMatrices[i][0][0], &outPacked[i]);
        }
    }

    void ComputeLinearFKAndSkinningPacked_AVX2(const BoneTransform* localTransforms,
                                              const int32_t* parentIndices,
                                              const glm::mat4* invBindMatrices,
                                              size_t totalBones,
                                              size_t activeBones,
                                              const glm::mat4* bindLocalMatrices,
                                              glm::mat4* outGlobals,
                                              PackedBoneMatrix3x4* outPackedSkinning) noexcept {
        alignas(32) glm::mat4 localStack[Skeleton::MaxSupportedJoints];
        const size_t n = std::min(activeBones, Skeleton::MaxSupportedJoints);

        size_t i = 0u;
        for (; i + 8u <= n; i += 8u) {
            alignas(32) float px[8], py[8], pz[8], rx[8], ry[8], rz[8], rw[8], sx[8], sy[8], sz[8];
            for (int k = 0; k < 8; ++k) {
                px[k] = localTransforms[i + k].Translation.x; py[k] = localTransforms[i + k].Translation.y; pz[k] = localTransforms[i + k].Translation.z;
                rx[k] = localTransforms[i + k].Rotation.x; ry[k] = localTransforms[i + k].Rotation.y; rz[k] = localTransforms[i + k].Rotation.z; rw[k] = localTransforms[i + k].Rotation.w;
                sx[k] = localTransforms[i + k].Scale.x; sy[k] = localTransforms[i + k].Scale.y; sz[k] = localTransforms[i + k].Scale.z;
            }
            TRSToMat4_8Wide_AVX2(px, py, pz, rx, ry, rz, rw, sx, sy, sz, localStack + i);
        }
        for (; i < n; ++i) {
            const glm::quat q = glm::normalize(localTransforms[i].Rotation);
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            const float xx = x + x, yy = y + y, zz = z + z;
            const float xxx = x * xx, yyy = y * yy, zzz = z * zz;
            const float xy = x * yy, xz = x * zz, yz = y * zz;
            const float wx = w * xx, wy = w * yy, wz = w * zz;
            const float sx = localTransforms[i].Scale.x, sy = localTransforms[i].Scale.y, sz = localTransforms[i].Scale.z;
            localStack[i][0] = glm::vec4((1.0f - (yyy + zzz)) * sx, (xy + wz) * sx, (xz - wy) * sx, 0.0f);
            localStack[i][1] = glm::vec4((xy - wz) * sy, (1.0f - (xxx + zzz)) * sy, (yz + wx) * sy, 0.0f);
            localStack[i][2] = glm::vec4((xz + wy) * sz, (yz - wx) * sz, (1.0f - (xxx + yyy)) * sz, 0.0f);
            localStack[i][3] = glm::vec4(localTransforms[i].Translation.x, localTransforms[i].Translation.y, localTransforms[i].Translation.z, 1.0f);
        }

        for (size_t b = 0u; b < n; ++b) {
            const int32_t pid = parentIndices[b];
            if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                MulMat4_FMA(&outGlobals[pid][0][0], &localStack[b][0][0], &outGlobals[b][0][0]);
            } else {
                outGlobals[b] = localStack[b];
            }
            MulMat4Pack3x4_FMA(&outGlobals[b][0][0], &invBindMatrices[b][0][0], &outPackedSkinning[b]);
        }
        if (bindLocalMatrices) {
            for (size_t b = n; b < totalBones; ++b) {
                const int32_t pid = parentIndices[b];
                if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                    MulMat4_FMA(&outGlobals[pid][0][0], &bindLocalMatrices[b][0][0], &outGlobals[b][0][0]);
                } else {
                    outGlobals[b] = bindLocalMatrices[b];
                }
            }
        }
    }

    void ComputeLinearFKSoAAndSkinningPacked_AVX2(const AnimationPoseSoA& poseSoA,
                                                 const int32_t* parentIndices,
                                                 const glm::mat4* invBindMatrices,
                                                 size_t totalBones,
                                                 size_t activeBones,
                                                 const glm::mat4* bindLocalMatrices,
                                                 glm::mat4* outGlobals,
                                                 PackedBoneMatrix3x4* outPackedSkinning) noexcept {
        alignas(32) glm::mat4 localStack[Skeleton::MaxSupportedJoints];
        const size_t n = std::min(activeBones, Skeleton::MaxSupportedJoints);
        const size_t paddedVecEnd = ((n) / 8u) * 8u;

        for (size_t i = 0u; i < paddedVecEnd; i += 8u) {
            TRSToMat4_8Wide_AVX2(
                poseSoA.PosX + i, poseSoA.PosY + i, poseSoA.PosZ + i,
                poseSoA.RotX + i, poseSoA.RotY + i, poseSoA.RotZ + i, poseSoA.RotW + i,
                poseSoA.ScaleX + i, poseSoA.ScaleY + i, poseSoA.ScaleZ + i,
                localStack + i);
        }
        if (paddedVecEnd < n && (paddedVecEnd + 8u) <= poseSoA.GetPaddedCount() && (paddedVecEnd + 8u) <= Skeleton::MaxSupportedJoints) {
            TRSToMat4_8Wide_AVX2(
                poseSoA.PosX + paddedVecEnd, poseSoA.PosY + paddedVecEnd, poseSoA.PosZ + paddedVecEnd,
                poseSoA.RotX + paddedVecEnd, poseSoA.RotY + paddedVecEnd, poseSoA.RotZ + paddedVecEnd, poseSoA.RotW + paddedVecEnd,
                poseSoA.ScaleX + paddedVecEnd, poseSoA.ScaleY + paddedVecEnd, poseSoA.ScaleZ + paddedVecEnd,
                localStack + paddedVecEnd);
        } else {
            for (size_t i = paddedVecEnd; i < n; ++i) {
                const BoneTransform bt(
                    glm::vec3(poseSoA.PosX[i], poseSoA.PosY[i], poseSoA.PosZ[i]),
                    glm::quat(poseSoA.RotW[i], poseSoA.RotX[i], poseSoA.RotY[i], poseSoA.RotZ[i]),
                    glm::vec3(poseSoA.ScaleX[i], poseSoA.ScaleY[i], poseSoA.ScaleZ[i]));
                localStack[i] = bt.ToMatrix();
            }
        }

        for (size_t b = 0u; b < n; ++b) {
            const int32_t pid = parentIndices[b];
            if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                MulMat4_FMA(&outGlobals[pid][0][0], &localStack[b][0][0], &outGlobals[b][0][0]);
            } else {
                outGlobals[b] = localStack[b];
            }
            MulMat4Pack3x4_FMA(&outGlobals[b][0][0], &invBindMatrices[b][0][0], &outPackedSkinning[b]);
        }
        if (bindLocalMatrices) {
            for (size_t b = n; b < totalBones; ++b) {
                const int32_t pid = parentIndices[b];
                if (pid >= 0 && pid < static_cast<int32_t>(b)) {
                    MulMat4_FMA(&outGlobals[pid][0][0], &bindLocalMatrices[b][0][0], &outGlobals[b][0][0]);
                } else {
                    outGlobals[b] = bindLocalMatrices[b];
                }
            }
        }
    }

} // namespace Kite::Detail::AVX2
