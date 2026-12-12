#include <Kite/RHISceneRenderer.hpp>
#include "RHISceneRendererPasses.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include <Kite/VirtualShadowMapManager.hpp>
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PhysicalAtmospherePass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PassShaderUtils.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/Log.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

namespace Kite {
    using namespace Kite::RHI;
    RHIPipelineLayout& RHISceneRenderer::GetPipelineLayout() {
        return m_ForwardOpaquePass->GetPipelineLayout();
    }

    nri::Pipeline* RHISceneRenderer::GetPipeline() const {
        return m_ForwardOpaquePass->GetPipeline();
    }

    nri::Pipeline* RHISceneRenderer::GetHDRPipeline() const {
        return m_ForwardOpaquePass->GetHDRPipeline();
    }

    const RHICascadedShadows& RHISceneRenderer::GetCascadedShadows() const {
        return m_ShadowPass->GetCascadedShadows();
    }

    RHICascadedShadows& RHISceneRenderer::GetCascadedShadows() {
        return m_ShadowPass->GetCascadedShadows();
    }

    RHILocalShadows& RHISceneRenderer::GetLocalShadows() {
        return m_ShadowPass->GetLocalShadows();
    }

    const RHIBuffer& RHISceneRenderer::GetReflectionProbeBuffer() const {
        return m_EnvironmentCoordinator->GetReflectionProbeBuffer();
    }

    const RHITexture& RHISceneRenderer::GetAreaLightLTC() const {
        return m_ForwardOpaquePass->GetAreaLightLTC();
    }

    uint32_t RHISceneRenderer::GetLastCameraGPUIndirectBatchCount() const {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetCameraIndirectBatchCount() : 0u;
    }

    uint32_t RHISceneRenderer::GetLastCameraGPUIndirectCandidateCount() const {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetCameraIndirectCandidateCount() : 0u;
    }

    bool RHISceneRenderer::WasLastVisibilityBinnedResolveUsed() const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->WasLastBinnedResolveUsed();
    }

    bool RHISceneRenderer::WasLastVisibilityTwoPhaseHiZUsed() const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->WasLastTwoPhaseHiZUsed();
    }

    uint32_t RHISceneRenderer::GetLastVisibilityDAGCandidateCount() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastDAGCandidateCount() : 0u;
    }

    bool RHISceneRenderer::ReadbackLastTessellation(VisBufferTessStats& stats) const {
        stats = {};
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->ReadbackTessellation(stats);
    }

    bool RHISceneRenderer::ReadbackLastVisibilityBinnedTelemetry(VisBinTelemetry& outTelemetry) const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->GetPass().ReadbackBinnedTelemetry(outTelemetry);
    }

    bool RHISceneRenderer::ReadbackLastDeferredTileTelemetry(VisDeferredTileTelemetry& outTelemetry) const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->GetPass().ReadbackDeferredTileTelemetry(outTelemetry);
    }

    bool RHISceneRenderer::ReadbackLastVisibilityWaveTelemetry(std::array<uint32_t, 4>& outCounters) const {
        outCounters = {};
        if (!m_VisibilityBufferScenePass) {
            return false;
        }
        uint32_t fastExec = 0u;
        uint32_t slowFallback = 0u;
        if (!m_VisibilityBufferScenePass->GetPass().ReadbackWaveTelemetry(fastExec, slowFallback)) {
            return false;
        }
        outCounters[0] = fastExec;
        outCounters[1] = slowFallback;
        return true;
    }

    bool RHISceneRenderer::WasLastPlanarCaptureSuccessful() const {
        return m_CaptureCoordinator->GetPlanarRenderSucceeded();
    }

    RHICompletionToken RHISceneRenderer::GetLastPlanarCaptureCompletion() const {
        return m_CaptureCoordinator->GetPlanarLastCompletion();
    }

    const PlanarReflectionCaptureResult& RHISceneRenderer::GetLastPlanarCaptureResult() const {
        return m_CaptureCoordinator->GetLastPlanarCaptureResult();
    }

    const std::unordered_map<uint32_t, std::string>& RHISceneRenderer::GetMaterialDiagnostics() const {
        return m_DrawListBuilder->GetMaterialDiagnostics();
    }

    void RHISceneRenderer::PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const {
        if (m_DrawListBuilder) {
            m_DrawListBuilder->PublishMaterialFeedback(scene, world);
        }
    }

    RHISampler& RHISceneRenderer::GetSampler() {
        return m_ForwardOpaquePass->GetSampler();
    }

    RHIDescriptorPool& RHISceneRenderer::GetDescriptorPool() {
        return m_ForwardOpaquePass->GetDescriptorPool();
    }

    nri::DescriptorSet* RHISceneRenderer::GetDefaultDescriptorSet() const {
        return m_ForwardOpaquePass->GetDefaultDescriptorSet();
    }

    nri::DescriptorSet* RHISceneRenderer::GetForwardFogFallbackDescriptorSet() const {
        return m_ForwardOpaquePass->GetForwardFogFallbackDescriptorSet();
    }

    const RHIBuffer& RHISceneRenderer::GetDisabledFogConstantBuffer() const {
        return m_ForwardOpaquePass->GetDisabledFogConstantBuffer();
    }

    const RHIBuffer& RHISceneRenderer::GetDisabledDDGIConstantBuffer() const {
        return m_DDGIPass->GetDisabledConstantBuffer();
    }

    const RHIBuffer& RHISceneRenderer::GetDefaultInstanceBuffer() const {
        return m_ForwardOpaquePass->GetDefaultInstanceBuffer();
    }

    const RHITexture& RHISceneRenderer::GetDDGICaptureColor() const {
        return m_DDGIPass->GetCaptureColor();
    }

    const RHITexture& RHISceneRenderer::GetDDGICaptureDepth() const {
        return m_DDGIPass->GetCaptureDepth();
    }

    RHIMultiLightBuffer& RHISceneRenderer::GetLightBuffer() {
        return m_ForwardOpaquePass->GetLightBuffer();
    }

    const RHIMultiLightBuffer& RHISceneRenderer::GetLightBuffer() const {
        return m_ForwardOpaquePass->GetLightBuffer();
    }

    void RHISceneRenderer::SetRenderTargetFormat(RHITextureFormat colorFormat, RHITextureFormat depthFormat) {
        m_CurrentColorFormat = ToNRIFormat(colorFormat);
        m_CurrentDepthFormat = ToNRIFormat(depthFormat);
    }

    RHITextureFormat RHISceneRenderer::GetRenderTargetColorFormat() const {
        if (m_CurrentColorFormat == nri::Format::RGBA16_SFLOAT) return RHITextureFormat::RGBA16_FLOAT;
        if (m_CurrentColorFormat == nri::Format::BGRA8_UNORM) return RHITextureFormat::BGRA8_UNORM;
        return RHITextureFormat::RGBA8_UNORM;
    }

    RHITextureFormat RHISceneRenderer::GetRenderTargetDepthFormat() const {
        if (m_CurrentDepthFormat == nri::Format::D24_UNORM_S8_UINT) return RHITextureFormat::D24_UNORM_S8_UINT;
        return RHITextureFormat::D32_FLOAT;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreatePipeline(
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        SurfaceType surfaceType, CullMode cullMode,
        bool depthWrite, bool reflectionTerms,
        bool reverseWinding, bool sssTerms, bool skinned) {
        return m_ForwardOpaquePass->GetOrCreatePipeline(
            colorFormat, depthFormat, sampleCount, surfaceType, cullMode,
            depthWrite, reflectionTerms, reverseWinding, sssTerms, skinned);
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateSkyboxPipeline(
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        bool reflectionTerms, bool sssTerms) {
        return m_SkyboxAndResolvePass->GetOrCreateSkyboxPipeline(
            colorFormat, depthFormat, sampleCount, reflectionTerms, sssTerms);
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateDDGICapturePipeline(bool skinned) {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetOrCreateDDGICapturePipeline(skinned) : nullptr;
    }

    void RHISceneRenderer::SetIBLMaps(const std::shared_ptr<RHITexture>& irradiance,
                                      const std::shared_ptr<RHITexture>& prefilter,
                                      const std::shared_ptr<RHITexture>& brdfLUT) {
        m_EnvironmentCoordinator->SetIBLMaps(irradiance, prefilter, brdfLUT);
        m_ForwardOpaquePass->InvalidateBoundIBL();
        if (m_ForwardOpaquePass->IsInitialized()) {
            auto& pool = m_ForwardOpaquePass->GetDescriptorPool();
            auto* defaultSet = m_ForwardOpaquePass->GetDefaultDescriptorSet();
            if (irradiance && prefilter && brdfLUT && defaultSet && pool.IsValid() && !pool.IsInUse()) {
                const std::array<nri::Descriptor*, 3> descriptors = {
                    irradiance->GetSRV(),
                    prefilter->GetSRV(),
                    brdfLUT->GetSRV()
                };
                m_DrawListBuilder->UpdateAllMaterialTextures(pool, defaultSet, 0, 6, descriptors);
            }
        }
    }

    void RHISceneRenderer::SetUseIBL(bool useIBL) {
        m_EnvironmentCoordinator->SetUseIBL(useIBL);
    }

    bool RHISceneRenderer::IsIBLEnabled() const {
        return m_EnvironmentCoordinator->IsIBLEnabled();
    }

    RHIEnvironment& RHISceneRenderer::GetEnvironment() {
        return m_EnvironmentCoordinator->GetEnvironment();
    }

    const RHIEnvironment& RHISceneRenderer::GetEnvironment() const {
        return m_EnvironmentCoordinator->GetEnvironment();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetIrradianceMap() const {
        return m_EnvironmentCoordinator->GetIrradianceMap();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetPrefilterMap() const {
        return m_EnvironmentCoordinator->GetPrefilterMap();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetBRDFLUT() const {
        return m_EnvironmentCoordinator->GetBRDFLUT();
    }

    std::string RHISceneRenderer::ResolveDynamicProbeKey(const RenderReflectionProbe& probe) {
        return Passes::CaptureCoordinator::ResolveDynamicProbeKey(probe);
    }

    std::string RHISceneRenderer::ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID) {
        return Passes::CaptureCoordinator::ResolveDynamicProbeKey(entityID, stableUUID);
    }

    ReflectionCaptureDomainStamps RHISceneRenderer::ComputeDynamicCaptureDomainStamps(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        return m_CaptureCoordinator->ComputeDynamicCaptureDomainStamps(world, probe, settings);
    }

    DynamicReflectionCaptureResult RHISceneRenderer::CaptureDynamicReflectionProbe(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings,
        const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride) {
        return m_CaptureCoordinator->CaptureDynamicReflectionProbe(world, probe, settings, policyOverride);
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(const std::string& probeKey) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(probeKey);
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(const RenderReflectionProbe& probe) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(ResolveDynamicProbeKey(probe));
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(probeKey, reason);
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(uint64_t entityID, UUID stableUUID, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(ResolveDynamicProbeKey(entityID, stableUUID), reason);
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(const RenderReflectionProbe& probe, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(ResolveDynamicProbeKey(probe), reason);
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        const std::string& probeKey) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(probeKey);
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        const RenderReflectionProbe& probe) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(ResolveDynamicProbeKey(probe));
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        const std::string& probeKey) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(probeKey);
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        const RenderReflectionProbe& probe) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(ResolveDynamicProbeKey(probe));
    }

    DynamicReflectionCaptureCacheStats RHISceneRenderer::GetDynamicReflectionCaptureCacheStats() const {
        return m_CaptureCoordinator->GetDynamicReflectionCaptureCacheStats();
    }

    OctahedralPrefilterStats RHISceneRenderer::GetOctahedralPrefilterStats() const {
        OctahedralPrefilterStats stats = m_CaptureCoordinator ? m_CaptureCoordinator->GetOctahedralPrefilterStats() : OctahedralPrefilterStats{};
        if (m_EnvironmentCoordinator) {
            const auto staticStats = m_EnvironmentCoordinator->GetActiveStaticOctahedralStats();
            stats.OctahedralProbeCount += staticStats.OctahedralProbeCount;
            stats.CubemapFallbackCount += staticStats.CubemapFallbackCount;
            stats.TotalOctahedralBytes += staticStats.TotalOctahedralBytes;
            stats.SavedVsCubemapBytes += staticStats.SavedVsCubemapBytes;
        }
        return stats;
    }

    std::string RHISceneRenderer::GetActiveProbeStorageSummary(ReflectionProbeStorageMode policyDefault) const {
        return m_EnvironmentCoordinator
            ? m_EnvironmentCoordinator->DescribeActiveProbeStorageSummary(policyDefault)
            : std::string(ReflectionProbeStorageModeToString(policyDefault));
    }

    void RHISceneRenderer::SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes) {
        m_CaptureCoordinator->SetDynamicReflectionCaptureCacheBudget(budgetBytes);
    }

    void RHISceneRenderer::ClearDynamicCaptureBudgetOverride() {
        m_CaptureCoordinator->ClearDynamicCaptureBudgetOverride();
    }

    void RHISceneRenderer::ClearDynamicReflectionProbes() {
        m_CaptureCoordinator->ClearDynamicReflectionProbes();
    }

    const DynamicReflectionCaptureResult& RHISceneRenderer::GetLastDynamicCaptureResult() const {
        return m_CaptureCoordinator->GetLastDynamicCaptureResult();
    }

    PlanarReflectionCaptureResult RHISceneRenderer::CapturePlanarReflection(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return m_CaptureCoordinator->CapturePlanarReflection(
            world, mainCamera, reflector, targetColor, targetDepth, settings, policyOverride);
    }

    PlanarReflectionCaptureResult RHISceneRenderer::CapturePlanarReflectionToTargets(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHIViewTargets& viewTargets,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return m_CaptureCoordinator->CapturePlanarReflectionToTargets(
            world, mainCamera, reflector, viewTargets, settings, policyOverride);
    }

    std::string RHISceneRenderer::ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector) {
        return Passes::CaptureCoordinator::ResolvePlanarReflectorKey(reflector);
    }

    std::string RHISceneRenderer::ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID) {
        return Passes::CaptureCoordinator::ResolvePlanarReflectorKey(entityID, stableUUID);
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(const std::string& reflectorKey) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(reflectorKey);
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(ResolvePlanarReflectorKey(entityID, stableUUID));
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(const RenderPlanarReflector& reflector) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(ResolvePlanarReflectorKey(reflector));
    }

    void RHISceneRenderer::InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(reflectorKey, reason);
    }

    void RHISceneRenderer::InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(ResolvePlanarReflectorKey(entityID, stableUUID), reason);
    }

    void RHISceneRenderer::InvalidatePlanarReflection(const RenderPlanarReflector& reflector, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(ResolvePlanarReflectorKey(reflector), reason);
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        const std::string& reflectorKey) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(reflectorKey);
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(ResolvePlanarReflectorKey(entityID, stableUUID));
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        const RenderPlanarReflector& reflector) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(ResolvePlanarReflectorKey(reflector));
    }

    PlanarReflectionCacheStats RHISceneRenderer::GetPlanarReflectionCacheStats() const {
        return m_CaptureCoordinator->GetPlanarReflectionCacheStats();
    }

    void RHISceneRenderer::ClearPlanarReflectionCaptures() {
        m_CaptureCoordinator->ClearPlanarReflectionCaptures();
    }

    PlanarReflectionDomainStamps RHISceneRenderer::ComputePlanarCaptureDomainStamps(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const SceneRenderSettings& settings) const {
        return m_CaptureCoordinator->ComputePlanarCaptureDomainStamps(
            world, mainCamera, reflector, targetWidth, targetHeight, settings);
    }

    bool RHISceneRenderer::InspectVFXGpuPoolCountersForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const {
        if (!m_VFXSimulationPass || !m_VFXSimulationPass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXSimulationPass->ReadbackPoolDiagnosticsForTest(poolKey, out);
    }

    bool RHISceneRenderer::InspectVFXRenderParticlesForTest(uint64_t poolKey, std::vector<VFXRenderParticle>& outParticles) const {
        if (!m_VFXSimulationPass || !m_VFXSimulationPass->IsInitialized()) {
            outParticles.clear();
            return false;
        }
        return m_VFXSimulationPass->ReadbackRenderParticlesForTest(poolKey, outParticles);
    }

    bool RHISceneRenderer::InspectVFXRibbonForTest(uint64_t poolKey, VFXGpuRibbonDiagnosticsReadback& out) const {
        if (!m_VFXSimulationPass || !m_VFXSimulationPass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXSimulationPass->ReadbackRibbonDiagnosticsForTest(poolKey, out);
    }

    uint32_t RHISceneRenderer::GetLastVFXSimulationBarrierCount() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? m_VFXSimulationPass->GetLastFrameBarrierCount()
            : 0u;
    }

    uint32_t RHISceneRenderer::GetLastVFXSimulationDispatchCount() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? m_VFXSimulationPass->GetLastFrameDispatchCount()
            : 0u;
    }

    uint32_t RHISceneRenderer::GetLastVFXOffscreenDrawCount() const {
        return (m_VFXTranslucentPass && m_VFXTranslucentPass->IsInitialized())
            ? m_VFXTranslucentPass->GetLastOffscreenDrawCount()
            : 0u;
    }

    uint32_t RHISceneRenderer::GetLastVFXFullResDrawCount() const {
        return (m_VFXTranslucentPass && m_VFXTranslucentPass->IsInitialized())
            ? m_VFXTranslucentPass->GetLastFullResDrawCount()
            : 0u;
    }

    bool RHISceneRenderer::InspectActiveClusterLightsForTest(uint32_t& outLightCount,
                                                               std::vector<ClusteredLightRecord>* outLights) const {
        if (!m_ClusterLightCuller || !m_ClusterLightCuller->IsValid()) {
            outLightCount = 0u;
            if (outLights) outLights->clear();
            return false;
        }
        return m_ClusterLightCuller->ReadbackActiveClusterLightCountForTest(outLightCount, outLights);
    }

    bool RHISceneRenderer::InspectVFXViewSortForTest(uint64_t viewKey,
                                                   uint64_t poolKey,
                                                   VFXGpuViewSortReadback& out) const {
        if (!m_VFXViewPreparePass || !m_VFXViewPreparePass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXViewPreparePass->ReadbackViewSortDiagnosticsForTest(viewKey, poolKey, out);
    }

    uint32_t RHISceneRenderer::GetForwardPoolAllocatedSetsTotalForTest() const {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetTotalAllocatedDescriptorSetsForTest() : 0u;
    }

} // namespace Kite
