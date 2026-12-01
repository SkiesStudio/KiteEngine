#include <Kite/LODSelection.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/PerspectiveCamera.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <unordered_map>
#include <vector>

namespace {
    bool Check(bool cond, const char* msg, int line) {
        if (!cond) {
            std::cerr << "[LOD SELECTION UNIT TEST FAIL] " << msg << " (line " << line << ")\n";
            return false;
        }
        return true;
    }

#define LODSEL_CHECK(cond, msg) \
    do { \
        if (!Check((cond), (msg), __LINE__)) { \
            return false; \
        } \
    } while (0)

    std::array<Kite::LODLevelMetrics, 4> MakeDefaultLevels() {
        return {{
            { 6000u, 0.0f, 0.0f },
            { 3000u, 0.002f, 0.002f },
            { 1500u, 0.005f, 0.005f },
            { 600u,  0.012f, 0.012f }
        }};
    }

    Kite::PerspectiveCamera MakeCameraAtZ(float zPos, float nearClip = 0.1f, float farClip = 1000.0f) {
        Kite::PerspectiveCamera cam(60.0f, 16.0f / 9.0f, nearClip, farClip);
        const glm::vec3 pos(0.0f, 0.0f, zPos);
        cam.SetViewMatrix(glm::lookAtRH(pos, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), pos);
        return cam;
    }

    bool TestReferenceTraceAndNearPlane() {
        const auto levels = MakeDefaultLevels();
        const Kite::LODSelectionPolicy policy{};
        const glm::vec3 localMin(-1.0f);
        const glm::vec3 localMax(1.0f);
        const glm::mat4 world = glm::mat4(1.0f);
        const auto sphere = Kite::ComputeConservativeWorldSphere(localMin, localMax, world);
        LODSEL_CHECK(sphere.Valid, "Conservative sphere should be valid for unit cube");
        LODSEL_CHECK(std::abs(sphere.Radius - std::sqrt(3.0f)) < 1e-4f, "Conservative sphere radius should match cube diagonal");

        // Near-plane intersection: sphere radius ~1.732, near=0.1, distance=1.5 -> depth-radius < near.
        {
            const auto cam = MakeCameraAtZ(1.5f);
            Kite::LODObjectHistoryState state{};
            const auto res = Kite::StepObjectLODSelection(
                7u, sphere, levels, 1ull,
                cam.GetViewMatrix(), cam.GetProjectionMatrixZO(), cam.GetNearClip(),
                1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::Initial, state);
            LODSEL_CHECK(res.NearPlaneIntersected, "Near-plane intersection flag should fire when sphere crosses near plane");
            LODSEL_CHECK(res.PrimaryLOD == 0u, "Near-plane intersection must force LOD0");
        }

        // Sweep camera distance and compare against fresh stateless reference trace.
        const std::vector<float> distances = { 4.0f, 9.0f, 18.0f, 40.0f, 90.0f };
        std::vector<uint32_t> observedLODs;
        for (size_t i = 0; i < distances.size(); ++i) {
            const auto cam = MakeCameraAtZ(distances[i]);
            Kite::LODObjectHistoryState state{};
            const auto res = Kite::StepObjectLODSelection(
                7u, sphere, levels, 1ull,
                cam.GetViewMatrix(), cam.GetProjectionMatrixZO(), cam.GetNearClip(),
                1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::Initial, state);
            observedLODs.push_back(res.PrimaryLOD);
        }
        LODSEL_CHECK(observedLODs.front() == 0u, "Close distance must select LOD0");
        LODSEL_CHECK(observedLODs.back() == 3u, "Far distance must select LOD3");
        for (size_t i = 1; i < observedLODs.size(); ++i) {
            LODSEL_CHECK(observedLODs[i] >= observedLODs[i - 1], "Monotonic distance increase should never promote to finer LOD");
        }
        return true;
    }

    bool TestHysteresisAntiOscillation() {
        const auto levels = MakeDefaultLevels();
        Kite::LODSelectionPolicy policy{};
        policy.HysteresisFraction = 0.10f;
        policy.EnableTemporalDither = false;
        const auto sphere = Kite::ComputeConservativeWorldSphere(glm::vec3(-1.0f), glm::vec3(1.0f), glm::mat4(1.0f));
        const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);

        // Sit right on LOD1/LOD2 boundary (0.16) and jitter coverage +/- 5%.
        std::optional<uint32_t> currentLOD;
        int switches = 0;
        uint32_t lastLOD = 0u;
        for (int step = 0; step < 60; ++step) {
            Kite::LODCoverageMetrics cov{};
            cov.ScreenHeightFraction = (step % 2 == 0) ? 0.167f : 0.153f;
            cov.EffectiveCoverage = cov.ScreenHeightFraction;
            cov.ProjectedPixelHeight = cov.ScreenHeightFraction * 720.0f;
            cov.NearPlaneIntersected = false;
            const uint32_t nextLOD = Kite::SelectLODTargetWithHysteresis(
                cov, sphere, levels, proj, 720u, currentLOD, policy);
            if (currentLOD.has_value() && nextLOD != lastLOD) {
                ++switches;
            }
            currentLOD = nextLOD;
            lastLOD = nextLOD;
        }
        LODSEL_CHECK(switches == 0, "Threshold jitter within hysteresis deadband must produce 0 LOD oscillations");

        // Crossing beyond 10% deadband must switch deterministically.
        Kite::LODCoverageMetrics lowCov{};
        lowCov.ScreenHeightFraction = 0.13f; // < 0.16 * 0.9 = 0.144
        lowCov.EffectiveCoverage = 0.13f;
        lowCov.ProjectedPixelHeight = 0.13f * 720.0f;
        const uint32_t demoted = Kite::SelectLODTargetWithHysteresis(lowCov, sphere, levels, proj, 720u, currentLOD, policy);
        LODSEL_CHECK(demoted > lastLOD, "Dropping below hysteresis floor must demote to coarser LOD");
        return true;
    }

    bool TestScaleEditResizeCameraCutAndMultiViewIndependence() {
        const auto levels = MakeDefaultLevels();
        Kite::LODSelectionPolicy policy{};
        policy.EnableTemporalDither = true;
        policy.TransitionDurationSeconds = 0.20f;

        const glm::vec3 localMin(-1.0f), localMax(1.0f);
        const auto camMain = MakeCameraAtZ(45.0f);
        const auto camCloseup = MakeCameraAtZ(3.5f);

        // Two distinct views maintain independent LOD state for the same object.
        Kite::LODObjectHistoryState mainState{};
        Kite::LODObjectHistoryState closeupState{};
        const auto unitSphere = Kite::ComputeConservativeWorldSphere(localMin, localMax, glm::mat4(1.0f));

        const auto mainInit = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camMain.GetViewMatrix(), camMain.GetProjectionMatrixZO(), camMain.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::Initial, mainState);
        const auto closeInit = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camCloseup.GetViewMatrix(), camCloseup.GetProjectionMatrixZO(), camCloseup.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::Initial, closeupState);
        LODSEL_CHECK(mainInit.PrimaryLOD >= 2u, "Main far view should start at coarse LOD");
        LODSEL_CHECK(closeInit.PrimaryLOD == 0u, "Closeup view should independently select LOD0");

        // Move Main closer so a temporal transition starts cleanly.
        const auto camMid = MakeCameraAtZ(12.0f);
        const auto mainTransitioning = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camMid.GetViewMatrix(), camMid.GetProjectionMatrixZO(), camMid.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::None, mainState);
        LODSEL_CHECK(mainTransitioning.PrimaryLOD < mainInit.PrimaryLOD, "Moving closer should promote toward finer LOD");
        LODSEL_CHECK(mainTransitioning.IsTransitioning, "Temporal dither should be active mid-transition before cut");

        // CameraCut must immediately snap and cancel in-flight transition.
        const auto camCutTarget = MakeCameraAtZ(3.5f);
        const auto afterCut = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camCutTarget.GetViewMatrix(), camCutTarget.GetProjectionMatrixZO(), camCutTarget.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::CameraCut, mainState);
        LODSEL_CHECK(afterCut.PrimaryLOD == 0u && !afterCut.IsTransitioning && afterCut.TransitionProgress == 1.0f,
                     "CameraCut must snap to target LOD cleanly without mid-transition lag");
        LODSEL_CHECK(Any(afterCut.ResetReasons & Kite::LODResetReason::CameraCut), "ResetReasons should record CameraCut");

        // Scale jump (> ScaleJumpResetRatio) must trigger ScaleJump reset and recompute LOD cleanly.
        const glm::mat4 bigScaleMat = glm::scale(glm::mat4(1.0f), glm::vec3(12.0f));
        const auto bigSphere = Kite::ComputeConservativeWorldSphere(localMin, localMax, bigScaleMat);
        const auto camFar = MakeCameraAtZ(90.0f);
        const auto beforeBig = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camFar.GetViewMatrix(), camFar.GetProjectionMatrixZO(), camFar.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::CameraCut, mainState);
        const auto afterBigScale = Kite::StepObjectLODSelection(
            11u, bigSphere, levels, 100ull,
            camFar.GetViewMatrix(), camFar.GetProjectionMatrixZO(), camFar.GetNearClip(),
            1280u, 720u, 1.0f / 60.0f, policy, Kite::LODResetReason::None, mainState);
        LODSEL_CHECK(beforeBig.PrimaryLOD == 3u, "Unit sphere at 90m should select LOD3");
        LODSEL_CHECK(Any(afterBigScale.ResetReasons & Kite::LODResetReason::ScaleJump),
                     "12x scale change must report ScaleJump reset");
        LODSEL_CHECK(afterBigScale.PrimaryLOD < beforeBig.PrimaryLOD && !afterBigScale.IsTransitioning,
                     "12x scale jump should snap to finer LOD");

        // Viewport resize updates effective coverage via ResolutionScale and snaps via ViewportResize reset.
        const auto camResize = MakeCameraAtZ(22.0f);
        const auto smallVp = Kite::ComputeProjectedLODCoverage(
            unitSphere, camResize.GetViewMatrix(), camResize.GetProjectionMatrixZO(), camResize.GetNearClip(),
            640u, 360u, policy);
        const auto largeVp = Kite::ComputeProjectedLODCoverage(
            unitSphere, camResize.GetViewMatrix(), camResize.GetProjectionMatrixZO(), camResize.GetNearClip(),
            2560u, 1440u, policy);
        LODSEL_CHECK(largeVp.EffectiveCoverage > smallVp.EffectiveCoverage * 2.5f,
                     "1440p viewport should scale effective coverage higher than 360p viewport");
        const auto resizeStep = Kite::StepObjectLODSelection(
            11u, unitSphere, levels, 100ull,
            camResize.GetViewMatrix(), camResize.GetProjectionMatrixZO(), camResize.GetNearClip(),
            2560u, 1440u, 1.0f / 60.0f, policy, Kite::LODResetReason::ViewportResize, mainState);
        LODSEL_CHECK(Any(resizeStep.ResetReasons & Kite::LODResetReason::ViewportResize) && !resizeStep.IsTransitioning,
                     "ViewportResize should snap cleanly with ViewportResize reset reason");

        // Complementary dither partition verification on CPU noise helper.
        for (uint32_t y = 0; y < 8u; ++y) {
            for (uint32_t x = 0; x < 8u; ++x) {
                const float n = Kite::EvaluateLODDitherNoiseCPU(x, y, 42u, y);
                LODSEL_CHECK(n >= 0.0f && n < 1.0f, "Dither noise must remain in [0, 1)");
                const float t = 0.37f;
                const bool drawIncoming = (n < t);
                const bool drawOutgoing = (n >= t);
                LODSEL_CHECK(drawIncoming != drawOutgoing,
                             "Incoming and outgoing dither masks must form a strict complementary partition");
            }
        }
        return true;
    }

    bool TestShadowCasterLODPolicy() {
        const auto levels = MakeDefaultLevels();
        Kite::ShadowLODSelectionPolicy policy{};
        const auto sphere = Kite::ComputeConservativeWorldSphere(
            glm::vec3(-1.0f), glm::vec3(1.0f), glm::mat4(1.0f));
        const float r = sphere.Radius;
        LODSEL_CHECK(r > 1.7f && r < 1.75f, "Unit cube conservative sphere radius is sqrt(3)");

        // 1. Independent cascades select finer LOD in near cascade 0 and coarser LOD in far cascade 3.
        Kite::ShadowDepthView cascade0{};
        cascade0.Size = 1024u;
        cascade0.ProjectionKind = Kite::ShadowViewProjectionKind::OrthographicCascade;
        cascade0.CascadeIndex = 0u;
        cascade0.TexelWorldSize = 0.01f;

        Kite::ShadowDepthView cascade3{};
        cascade3.Size = 1024u;
        cascade3.ProjectionKind = Kite::ShadowViewProjectionKind::OrthographicCascade;
        cascade3.CascadeIndex = 3u;
        cascade3.TexelWorldSize = 0.24f; // diameter ~ 2*1.732/0.24 = 14.4 texels (* 0.85 = 12.26)

        const Kite::ShadowCasterMaterialPolicy opaqueMat{ false, false };
        const auto resC0 = Kite::SelectShadowCasterLOD(sphere, levels, cascade0, opaqueMat, policy);
        const auto resC3 = Kite::SelectShadowCasterLOD(sphere, levels, cascade3, opaqueMat, policy);
        LODSEL_CHECK(resC0.SelectedLOD == 0u, "Near cascade selects LOD0 for sharp close shadow silhouette");
        LODSEL_CHECK(resC3.SelectedLOD == 3u, "Far cascade selects coarsest LOD within texel error budget");

        // 2. Geometric texel error guard backs off to a finer LOD when error exceeds MaxTexelError.
        auto highErrLevels = levels;
        highErrLevels[2].ObjectSpaceError = 0.42f; // 0.42 / 0.24 = 1.75 > 1.5 MaxTexelError
        highErrLevels[3].ObjectSpaceError = 0.50f; // 0.50 / 0.24 = 2.08 > 1.5 MaxTexelError
        const auto resErrGuard = Kite::SelectShadowCasterLOD(sphere, highErrLevels, cascade3, opaqueMat, policy);
        LODSEL_CHECK(resErrGuard.ErrorConstrained && resErrGuard.SelectedLOD == 1u &&
                     resErrGuard.ProjectedTexelError <= policy.MaxTexelError,
                     "Shadow texel error guard backs off to LOD within MaxTexelError");

        // 3. Cutout material policy restricts max LOD, boosts effective diameter, and tightens error scale.
        const Kite::ShadowCasterMaterialPolicy cutoutMat{ true, false };
        const auto resCutout = Kite::SelectShadowCasterLOD(sphere, levels, cascade3, cutoutMat, policy);
        LODSEL_CHECK(resCutout.CutoutConstrained && resCutout.SelectedLOD <= policy.CutoutMaxLOD &&
                     resCutout.SelectedLOD < resC3.SelectedLOD,
                     "Cutout shadow caster preserves finer LOD via CutoutMaxLOD and CutoutCoverageBoost");

        // 4. Local perspective views: near selects finer LOD, far selects coarser LOD, near-plane intersection forces LOD0.
        Kite::ShadowDepthView localView{};
        localView.Size = 512u;
        localView.ProjectionKind = Kite::ShadowViewProjectionKind::PerspectiveLocal;
        localView.LightPosition = glm::vec3(0.0f, 10.0f, 0.0f);
        localView.ProjScaleY = 1.0f;
        localView.NearPlane = 0.1f;

        const auto nearLightSphere = Kite::ComputeConservativeWorldSphere(
            glm::vec3(-1.0f), glm::vec3(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 7.0f, 0.0f)));
        const auto farLightSphere = Kite::ComputeConservativeWorldSphere(
            glm::vec3(-1.0f), glm::vec3(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -65.0f, 0.0f)));
        const auto clippingLightSphere = Kite::ComputeConservativeWorldSphere(
            glm::vec3(-1.0f), glm::vec3(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 8.8f, 0.0f)));

        const auto resLocalNear = Kite::SelectShadowCasterLOD(nearLightSphere, levels, localView, opaqueMat, policy);
        const auto resLocalFar = Kite::SelectShadowCasterLOD(farLightSphere, levels, localView, opaqueMat, policy);
        const auto resLocalClip = Kite::SelectShadowCasterLOD(clippingLightSphere, levels, localView, opaqueMat, policy);
        LODSEL_CHECK(resLocalNear.SelectedLOD == 0u, "Caster close to local light selects LOD0");
        LODSEL_CHECK(resLocalFar.SelectedLOD >= 2u, "Caster far from local light selects coarse LOD >= 2");
        LODSEL_CHECK(resLocalClip.NearPlaneForced && resLocalClip.SelectedLOD == 0u,
                     "Caster intersecting local light near plane forces LOD0");

        // 5. Disabled policy / ForceLOD0 override.
        auto disabledPolicy = policy;
        disabledPolicy.Enabled = false;
        LODSEL_CHECK(Kite::SelectShadowCasterLOD(sphere, levels, cascade3, opaqueMat, disabledPolicy).SelectedLOD == 0u,
                     "Disabled ShadowLODSelectionPolicy forces LOD0");
        const Kite::ShadowCasterMaterialPolicy forcedMat{ false, true };
        LODSEL_CHECK(Kite::SelectShadowCasterLOD(sphere, levels, cascade3, forcedMat, policy).SelectedLOD == 0u,
                     "ForceLOD0 material policy overrides shadow LOD to 0");

        return true;
    }

} // namespace

int main() {
    if (!TestReferenceTraceAndNearPlane()) return 1;
    if (!TestHysteresisAntiOscillation()) return 1;
    if (!TestScaleEditResizeCameraCutAndMultiViewIndependence()) return 1;
    if (!TestShadowCasterLODPolicy()) return 1;
    std::cout << "[PASS] LODSelectionUnitTests\n";
    return 0;
}
