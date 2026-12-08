#pragma once

#include <Kite/ReflectionService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHIEnvironment.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite::Passes {
    class CaptureCoordinator;

    class EnvironmentCoordinator {
    public:
        struct CaptureStateSnapshot {
            RHIEnvironment::SelectionSnapshot EnvironmentSelection;
            bool PreparedManualIBL = false;
            std::shared_ptr<RHI::RHITexture> ActiveProbePrefilter;
            RenderReflectionProbe ActiveProbeDesc{};
            bool HasActiveProbe = false;
            std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes> ActiveProbePrefilters{};
            std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes> ActiveProbeOctahedrals{};
            std::array<ReflectionProbeStorageMode, MaxActiveReflectionProbes> ActiveProbeStorageModes{};
            std::array<uint32_t, MaxActiveReflectionProbes> ActiveProbeOctMip0Sizes{};
            std::array<std::string, MaxActiveReflectionProbes> ActiveProbeFallbackReasons{};
            std::array<RenderReflectionProbe, MaxActiveReflectionProbes> ActiveProbeDescs{};
            std::array<bool, MaxActiveReflectionProbes> ActiveProbeStaleFlags{};
            OctahedralPrefilterStats OctahedralStats{};
            uint32_t ActiveProbeCount = 0;
        };

        EnvironmentCoordinator() = default;
        ~EnvironmentCoordinator() { Shutdown(); }

        EnvironmentCoordinator(const EnvironmentCoordinator&) = delete;
        EnvironmentCoordinator& operator=(const EnvironmentCoordinator&) = delete;

        bool Init();
        void Shutdown();

        void SetCaptureCoordinator(CaptureCoordinator* captureCoordinator) { m_CaptureCoordinator = captureCoordinator; }

        void SetIBLMaps(const std::shared_ptr<RHI::RHITexture>& irradiance,
                        const std::shared_ptr<RHI::RHITexture>& prefilter,
                        const std::shared_ptr<RHI::RHITexture>& brdfLUT);
        void SetDynamicSkyIBL(const std::shared_ptr<RHI::RHITexture>& irradiance,
                              const std::shared_ptr<RHI::RHITexture>& prefilter);
        void ClearDynamicSkyIBL();
        bool HasDynamicSkyIBL() const { return m_UseDynamicSkyIBL; }
        void SetUseIBL(bool useIBL) {
            m_UseIBL = useIBL;
            m_IBLAllowed = useIBL;
        }
        bool IsIBLEnabled() const { return m_IBLAllowed && (m_UseIBL || bool(m_Environment.Ready())); }
        bool GetUseIBL() const { return m_UseIBL; }
        bool IsIBLAllowed() const { return m_IBLAllowed; }
        bool IsPreparedManualIBL() const { return m_PreparedManualIBL; }
        void SetPreparedManualIBL(bool value) { m_PreparedManualIBL = value; }

        RHIEnvironment& GetEnvironment() { return m_Environment; }
        const RHIEnvironment& GetEnvironment() const { return m_Environment; }
        const std::shared_ptr<RHI::RHITexture>& GetIrradianceMap() const { return m_IrradianceMap; }
        const std::shared_ptr<RHI::RHITexture>& GetPrefilterMap() const { return m_PrefilterMap; }
        const std::shared_ptr<RHI::RHITexture>& GetBRDFLUT() const { return m_BRDFLUT; }

        std::shared_ptr<RHI::RHITexture> ActiveIrradiance() const;
        std::shared_ptr<RHI::RHITexture> ActivePrefilter() const;
        std::shared_ptr<RHI::RHITexture> ActiveBRDF() const;

        bool IsCaptureFeedbackTexture(const RHI::RHITexture& texture) const;

        static std::vector<ReflectionSampleBounds> CollectReflectionSampleBounds(const RenderWorld& world);

        RHIReflectionProbeBufferData BuildReflectionProbeBufferData(
            const ReflectionFrame& reflectionFrame,
            bool useIBL,
            bool useSSR,
            float envIntensity,
            const glm::vec3& skyAmbientColor,
            bool diffuseOnly,
            float skyRotationRad) const;

        ReflectionPublication PrepareReflectionProbe(const ReflectionFrame& reflectionFrame,
                                                     const RenderWorld& world,
                                                     const std::optional<RenderWorld::SceneIdentity>& captureSource,
                                                     const SceneRenderSettings& settings = SceneRenderSettings{});

        bool BeginFrame();
        void StampCompletion(RHI::RHICompletionToken token) { m_ReflectionProbeRing.StampAllActiveInUse(token); }

        RHI::RHIBuffer& GetReflectionProbeBuffer() { return m_ReflectionProbeRing.GetActiveRef(); }
        const RHI::RHIBuffer& GetReflectionProbeBuffer() const { return m_ReflectionProbeRing.GetActiveRef(); }

        bool HasActiveReflectionProbe() const { return m_HasActiveReflectionProbe; }
        const RenderReflectionProbe& GetActiveReflectionProbe() const { return m_ActiveReflectionProbe; }
        const std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes>& GetActiveProbePrefilters() const {
            return m_ActiveReflectionProbePrefilters;
        }
        const std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes>& GetActiveProbeOctahedrals() const {
            return m_ActiveReflectionProbeOctahedrals;
        }
        const std::array<ReflectionProbeStorageMode, MaxActiveReflectionProbes>& GetActiveProbeStorageModes() const {
            return m_ActiveReflectionProbeStorageModes;
        }
        const std::array<std::string, MaxActiveReflectionProbes>& GetActiveProbeFallbackReasons() const {
            return m_ActiveReflectionProbeFallbackReasons;
        }
        const OctahedralPrefilterStats& GetActiveOctahedralStats() const { return m_ActiveOctahedralStats; }
        OctahedralPrefilterStats GetActiveStaticOctahedralStats() const;
        std::string DescribeActiveProbeStorageSummary(ReflectionProbeStorageMode policyDefault) const;

        std::array<RHI::RHIResourceHandle, 3>& BoundIBL() { return m_BoundIBL; }
        void InvalidateBoundIBL() { m_BoundIBL = {}; }

        void ClearActiveProbes();
        void OnDynamicProbeEvicted(const RHI::RHIResourceHandle& evictedHandle);

        CaptureStateSnapshot SnapshotCaptureState() const;
        void RestoreCaptureState(CaptureStateSnapshot&& snapshot);

    private:
        CaptureCoordinator* m_CaptureCoordinator = nullptr;
        std::shared_ptr<RHI::RHITexture> m_IrradianceMap;
        std::shared_ptr<RHI::RHITexture> m_PrefilterMap;
        std::shared_ptr<RHI::RHITexture> m_BRDFLUT;
        std::shared_ptr<RHI::RHITexture> m_DynamicSkyIrradiance;
        std::shared_ptr<RHI::RHITexture> m_DynamicSkyPrefilter;
        bool m_UseDynamicSkyIBL = false;
        bool m_UseIBL = false;
        bool m_IBLAllowed = true;
        bool m_PreparedManualIBL = false;
        RHIEnvironment m_Environment;
        std::array<RHI::RHIResourceHandle, 3> m_BoundIBL{};

        struct StaticOctahedralProbeEntry {
            RHI::RHIResourceHandle SourcePrefilterHandle{};
            std::shared_ptr<RHI::RHITexture> Octahedral;
            uint32_t OctMip0Size = 0;
            uint32_t OctMipCount = 0;
            bool Failed = false;
            std::string Diagnostic;
        };

        std::unordered_map<std::string, std::unique_ptr<RHIEnvironment>> m_ReflectionProbeEnvironments;
        std::unordered_map<std::string, StaticOctahedralProbeEntry> m_StaticOctahedralProbes;
        std::shared_ptr<RHI::RHITexture> m_ActiveReflectionProbePrefilter;
        RenderReflectionProbe m_ActiveReflectionProbe{};
        bool m_HasActiveReflectionProbe = false;
        std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes> m_ActiveReflectionProbePrefilters{};
        std::array<std::shared_ptr<RHI::RHITexture>, MaxActiveReflectionProbes> m_ActiveReflectionProbeOctahedrals{};
        std::array<ReflectionProbeStorageMode, MaxActiveReflectionProbes> m_ActiveReflectionProbeStorageModes{};
        std::array<uint32_t, MaxActiveReflectionProbes> m_ActiveReflectionProbeOctMip0Sizes{};
        std::array<std::string, MaxActiveReflectionProbes> m_ActiveReflectionProbeFallbackReasons{};
        std::array<RenderReflectionProbe, MaxActiveReflectionProbes> m_ActiveReflectionProbes{};
        std::array<bool, MaxActiveReflectionProbes> m_ActiveReflectionProbeStale{};
        OctahedralPrefilterStats m_ActiveOctahedralStats{};
        uint32_t m_ActiveReflectionProbeCount = 0;
        RHI::RHIBufferRing m_ReflectionProbeRing;
    };
}
