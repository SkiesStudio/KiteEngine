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

    bool RHISceneRenderer::InspectVFXViewSortForTest(uint64_t viewKey,
                                                   uint64_t poolKey,
                                                   VFXGpuViewSortReadback& out) const {
        if (!m_VFXViewPreparePass || !m_VFXViewPreparePass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXViewPreparePass->ReadbackViewSortDiagnosticsForTest(viewKey, poolKey, out);
    }

    void RHISceneRenderer::SetSkyboxParameters(const SkyboxComponent& skybox) {
        m_SkyboxAndResolvePass->SetSkyboxParameters(skybox);
    }

    const SkyboxComponent& RHISceneRenderer::GetSkyboxParameters() const {
        return m_SkyboxAndResolvePass->GetSkyboxParameters();
    }

    SkyboxComponent& RHISceneRenderer::GetSkyboxParameters() {
        return m_SkyboxAndResolvePass->GetSkyboxParameters();
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastVisBufferTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastVisBufferTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverNormalTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverNormalTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverMaterialTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverMaterialTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverMotionValidityTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverMotionValidityTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastCorrespondenceTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastCorrespondenceTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastStage1ReceiverNormalTexture() const {
        return m_LastStage1ReceiverNormal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastStage1ReceiverLayerMaskTexture() const {
        return m_LastStage1ReceiverMask;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferBaseColorTexture() const {
        return m_LastDecalDBufferBaseColor;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferNormalTexture() const {
        return m_LastDecalDBufferNormal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferRoughMetalTexture() const {
        return m_LastDecalDBufferRoughMetal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalCorrespondenceTexture() const {
        return m_LastDecalCorrespondence;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastPrevDecalCorrespondenceTexture() const {
        return m_LastPrevDecalCorrespondence;
    }

    uint32_t RHISceneRenderer::GetDecalCachedMaterialGenerationForTest(const std::string& materialPath) const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetCachedMaterialGeneration(materialPath) : 0u;
    }

    size_t RHISceneRenderer::GetDecalPendingRetiredLeaseCountForTest() const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetPendingRetiredLeaseCount() : 0u;
    }

    RHI::RHIResourceLayout RHISceneRenderer::GetLastDecalDBufferResourceLayout() const {
        return m_LastDecalDBufferLayout;
    }

    DecalOverflowTelemetry RHISceneRenderer::GetLastDecalOverflowTelemetry() const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetLatestTelemetry() : DecalOverflowTelemetry{};
    }

    VSMRenderTelemetry RHISceneRenderer::GetVSMTelemetryForView(uint64_t viewKey) const {
        if (const auto it = m_VSMManagersByView.find(viewKey); it != m_VSMManagersByView.end() && it->second) {
            const_cast<VirtualShadowMapManager*>(it->second.get())->PollCompletedReadbacks();
            return it->second->GetTelemetry();
        }
        return {};
    }

    VSMCullTelemetry RHISceneRenderer::GetVSMCullTelemetry() const {
        if (m_VSMClusterCull) {
            m_VSMClusterCull->PollCompletedTelemetry();
            return m_VSMClusterCull->GetLastTelemetry();
        }
        return {};
    }

    bool RHISceneRenderer::ReadbackLastVSMCullTelemetryForTest(VSMCullTelemetry& outTelemetry) const {
        return m_VSMClusterCull && m_VSMClusterCull->ReadbackLastTelemetryNowForTest(outTelemetry);
    }

    VirtualShadowMapManager* RHISceneRenderer::GetVSMManagerForTest(uint64_t viewKey) {
        if (const auto it = m_VSMManagersByView.find(viewKey); it != m_VSMManagersByView.end()) {
            return it->second.get();
        }
        return nullptr;
    }

    size_t RHISceneRenderer::GetVSMViewManagerCountForTest() const {
        return m_VSMManagersByView.size();
    }

    bool RHISceneRenderer::ReadbackLastDecalTileCullForTest(std::vector<uint32_t>& outTileCounts,
                                                          std::vector<uint32_t>& outTileIndices,
                                                          DecalOverflowTelemetry& outTelemetry,
                                                          uint32_t* outTileCountX,
                                                          uint32_t* outTileCountY) const {
        outTileCounts.clear();
        outTileIndices.clear();
        outTelemetry = {};
        if (!m_DecalBufferPass || m_LastDecalDispatchWidth == 0u || m_LastDecalDispatchHeight == 0u) {
            return false;
        }
        if (outTileCountX) {
            *outTileCountX = std::max(1u, (m_LastDecalDispatchWidth + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        }
        if (outTileCountY) {
            *outTileCountY = std::max(1u, (m_LastDecalDispatchHeight + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        }
        return m_DecalBufferPass->ReadbackLastDispatchForTest(
            m_LastDecalDispatchWidth, m_LastDecalDispatchHeight, outTileCounts, outTileIndices, outTelemetry);
    }

    uint32_t RHISceneRenderer::GetPhysicsDebugLineCount() const {
        static_assert(MaxGPUTimestampQueries == 512,
                      "M24-C3.2: MaxGPUTimestampQueries must be 512 (255 pass pairs per frame slot)");
        return m_PhysicsDebugRenderer
            ? (std::max(m_PhysicsDebugRenderer->GetPreparedVertexCount(), m_PhysicsDebugRenderer->GetFlushedVertexCount()) / 2u)
            : 0u;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastOpaqueSceneNormalTexture() const {
        return m_LastOpaqueSceneNormal;
    }

    nri::Pipeline* RHISceneRenderer::GetSkyboxPipeline() const {
        return m_SkyboxAndResolvePass->GetSkyboxPipeline();
    }

    nri::Pipeline* RHISceneRenderer::GetHDRSkyboxPipeline() const {
        return m_SkyboxAndResolvePass->GetHDRSkyboxPipeline();
    }

    RHIPipelineLayout& RHISceneRenderer::GetSkyboxPipelineLayout() {
        return m_SkyboxAndResolvePass->GetSkyboxPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetSkyboxConstantBuffer() {
        return m_SkyboxAndResolvePass->GetSkyboxConstantBuffer();
    }

    nri::Pipeline* RHISceneRenderer::GetToneMappingPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetToneMappingPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetHDRToneMappingPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetHDRToneMappingPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateToneMappingPipeline(nri::Format colorFormat) {
        return m_PostProcessPass ? m_PostProcessPass->GetOrCreateToneMappingPipeline(colorFormat) : nullptr;
    }

    RHIPipelineLayout& RHISceneRenderer::GetToneMappingPipelineLayout() {
        return m_PostProcessPass->GetToneMappingPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetToneMappingConstantBuffer() {
        return m_PostProcessPass->GetToneMappingConstantBuffer();
    }

    nri::Pipeline* RHISceneRenderer::GetFXAAPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetFXAAPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetHDRFXAAPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetHDRFXAAPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateFXAAPipeline(nri::Format colorFormat) {
        return m_PostProcessPass ? m_PostProcessPass->GetOrCreateFXAAPipeline(colorFormat) : nullptr;
    }

    RHIPipelineLayout& RHISceneRenderer::GetFXAAPipelineLayout() {
        return m_PostProcessPass->GetFXAAPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetFXAAConstantBuffer() {
        return m_PostProcessPass->GetFXAAConstantBuffer();
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             RHITexture* inputHDR,
                                             RHITexture* outputTarget,
                                             const RHIToneMappingConstants& constants) {
        if (!inputHDR || !inputHDR->IsValid() || !outputTarget || !outputTarget->IsValid()) return false;
        return RenderToneMapping(cmd,
                                 inputHDR->GetSRV(),
                                 outputTarget->GetNative(),
                                 outputTarget->GetRTV(),
                                 outputTarget->GetWidth(),
                                 outputTarget->GetHeight(),
                                 ToNRIFormat(outputTarget->GetFormat()),
                                 constants);
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             RHITexture* inputHDR,
                                             RHITexture* outputTarget,
                                             const SceneRenderSettings& settings) {
        if (!m_PostProcessPass) return false;
        if (!settings.ColorLUTPath.empty()) {
            m_PostProcessPass->SyncColorGradingLUT(settings.ColorLUTPath);
        }
        const RHIToneMappingConstants constants = Passes::PostProcessPass::BuildToneMappingConstants(
            settings, false, m_PostProcessPass->GetActiveColorLUTSRV() != nullptr);
        return RenderToneMapping(cmd, inputHDR, outputTarget, constants);
    }

    bool RHISceneRenderer::SetColorGradingLUTFromCubeText(std::string_view cubeText, std::string* outError) {
        return m_PostProcessPass && m_PostProcessPass->SetColorGradingLUTFromCubeText(cubeText, outError);
    }

    bool RHISceneRenderer::LoadColorGradingLUTFile(const std::filesystem::path& path, std::string* outError) {
        return m_PostProcessPass && m_PostProcessPass->LoadColorGradingLUTFile(path, outError);
    }

    void RHISceneRenderer::ClearColorGradingLUT() {
        if (m_PostProcessPass) {
            m_PostProcessPass->ClearColorGradingLUT();
        }
    }

    bool RHISceneRenderer::HasCustomColorGradingLUT() const {
        return m_PostProcessPass && m_PostProcessPass->HasCustomColorGradingLUT();
    }

    std::string RHISceneRenderer::GetLastColorLUTDiagnostic() const {
        return m_PostProcessPass ? m_PostProcessPass->GetLastColorLUTDiagnostic() : std::string{};
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             nri::Descriptor* inputHDR_SRV,
                                             nri::Texture* outputTarget,
                                             nri::Descriptor* outputRTV,
                                             uint32_t width, uint32_t height,
                                             nri::Format outFormat,
                                             const RHIToneMappingConstants& constants,
                                             RHIBuffer* frameConstants,
                                             nri::Descriptor* exposureSRV) {
        if (!m_Initialized || !m_PostProcessPass) return false;
        if (!m_PostProcessPass->RenderToneMapping(cmd, inputHDR_SRV, outputTarget, outputRTV,
                width, height, outFormat, constants, frameConstants, exposureSRV)) {
            return false;
        }
        m_LastDrawCallCount++;
        return true;
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      RHITexture* inputTexture,
                                      RHITexture* outputTarget,
                                      const RHIFXAAConstants& constants) {
        if (!inputTexture || !inputTexture->IsValid() || !outputTarget || !outputTarget->IsValid()) return false;
        return RenderFXAA(cmd,
                          inputTexture->GetSRV(),
                          outputTarget->GetNative(),
                          outputTarget->GetRTV(),
                          outputTarget->GetWidth(),
                          outputTarget->GetHeight(),
                          ToNRIFormat(outputTarget->GetFormat()),
                          constants);
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      RHITexture* inputTexture,
                                      RHITexture* outputTarget,
                                      const SceneRenderSettings& settings) {
        if (!outputTarget || !outputTarget->IsValid()) return false;
        RHIFXAAConstants constants{};
        constants.ScreenSize = glm::vec4(
            static_cast<float>(outputTarget->GetWidth()),
            static_cast<float>(outputTarget->GetHeight()),
            1.0f / static_cast<float>(outputTarget->GetWidth()),
            1.0f / static_cast<float>(outputTarget->GetHeight()));
        constants.FXAAParams = glm::vec4(settings.FXAASubpixQuality, settings.FXAAEdgeThreshold, settings.FXAAEdgeThresholdMin, 0.0f);
        return RenderFXAA(cmd, inputTexture, outputTarget, constants);
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      nri::Descriptor* inputSRV,
                                      nri::Texture* outputTarget,
                                      nri::Descriptor* outputRTV,
                                      uint32_t width, uint32_t height,
                                      nri::Format outFormat,
                                      const RHIFXAAConstants& constants,
                                      nri::Descriptor* depthSRV,
                                      RHIBuffer* frameConstants) {
        if (!m_Initialized || !m_PostProcessPass) return false;
        if (!m_PostProcessPass->RenderFXAA(cmd, inputSRV, outputTarget, outputRTV,
                width, height, outFormat, constants, depthSRV, frameConstants)) {
            return false;
        }
        m_LastDrawCallCount++;
        return true;
    }

    uint32_t RHISceneRenderer::PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                                          uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
        if (!m_ObjectPicker || !m_ObjectPicker->IsInitialized()) {
            return RHIObjectPicker::InvalidEntityID;
        }
        return m_ObjectPicker->Pick(world, camera, width, height, x, y, &m_MaterialTextures);
    }

    uint32_t RHISceneRenderer::PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                                          uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
        if (!m_ObjectPicker || !m_ObjectPicker->IsInitialized() || !scene) {
            return RHIObjectPicker::InvalidEntityID;
        }
        const uint64_t deviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
        const auto sceneLifetime = scene->GetLifetime();
        const uint64_t lifetimeEpoch = sceneLifetime ? sceneLifetime->Epoch.load(std::memory_order_relaxed) : 0ull;
        const uint64_t sceneGen = scene->GetSceneGeneration();
        const uint64_t transformRev = scene->GetEffectiveTransformRevision();

        auto matNear = [](const glm::mat4& a, const glm::mat4& b) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (std::abs(a[c][r] - b[c][r]) > 1e-5f) return false;
                }
            }
            return true;
        };

        const RenderWorld* targetWorld = nullptr;
        RenderWorld fallbackWorld;
        uint32_t pickWidth = width;
        uint32_t pickHeight = height;
        uint32_t pickX = x;
        uint32_t pickY = y;
        if (m_HasLastPresentedPickWorld &&
            m_LastPresentedPickDeviceEpoch == deviceEpoch &&
            m_LastPresentedPickWorld.SceneInstanceID == scene->GetInstanceId() &&
            m_LastPresentedPickWorld.SceneLifetimeEpoch == lifetimeEpoch &&
            m_LastPresentedPickWorld.ViewSceneRevision.has_value() &&
            *m_LastPresentedPickWorld.ViewSceneRevision == sceneGen &&
            m_LastPresentedPickWorld.SceneRevision == transformRev &&
            ((m_LastPresentedPickWidth == width && m_LastPresentedPickHeight == height) ||
             (m_LastPresentedOutputWidth == width && m_LastPresentedOutputHeight == height)) &&
            matNear(m_LastPresentedPickCamera.GetViewMatrix(), camera.GetViewMatrix()) &&
            matNear(m_LastPresentedPickCamera.GetProjectionMatrix(), camera.GetProjectionMatrix())) {
            targetWorld = &m_LastPresentedPickWorld;
            if (m_LastPresentedPickWidth != width || m_LastPresentedPickHeight != height) {
                pickWidth = m_LastPresentedPickWidth;
                pickHeight = m_LastPresentedPickHeight;
                RHIObjectPicker::MapDisplayToInternalPixel(x, y, width, height, pickWidth, pickHeight, pickX, pickY);
            }
        } else {
            SceneExtractionOptions opts;
            opts.CameraOverride = &camera;
            opts.UpdateTransforms = true;
            opts.FallbackAspectRatio = height > 0
                ? (static_cast<float>(width) / static_cast<float>(height))
                : 1.0f;
            fallbackWorld = ExtractRenderWorld(*scene, opts);
            if (!fallbackWorld.ErrorMessage.empty() || !ResolveRenderWorldResources(fallbackWorld)) {
                return RHIObjectPicker::InvalidEntityID;
            }
            targetWorld = &fallbackWorld;
        }

        const ObjectPickResult pick = m_ObjectPicker->PickDetailed(
            *targetWorld,
            camera,
            pickWidth,
            pickHeight,
            pickX,
            pickY,
            &m_MaterialTextures,
            (targetWorld == &m_LastPresentedPickWorld) ? &m_LastPresentedPickLODs : nullptr);
        if (!pick.Valid || pick.EntityID == RHIObjectPicker::InvalidEntityID) {
            return RHIObjectPicker::InvalidEntityID;
        }
        const auto& registry = scene->GetRegistry();
        const auto ent = static_cast<entt::entity>(pick.EntityID);
        if (!registry.valid(ent)) {
            return RHIObjectPicker::InvalidEntityID;
        }
        if (pick.StableUUID != 0) {
            const auto* idComp = registry.try_get<IDComponent>(ent);
            if (!idComp || idComp->ID != pick.StableUUID) {
                return RHIObjectPicker::InvalidEntityID;
            }
        }
        return pick.EntityID;
    }

    ComputeSkinningTelemetry RHISceneRenderer::GetComputeSkinningTelemetry() const {
        return m_ComputeSkinningArena ? m_ComputeSkinningArena->GetTelemetry() : ComputeSkinningTelemetry{};
    }

    const RHI::RHIPipelineLayout* RHISceneRenderer::GetVFXSimulationPipelineLayout() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? &m_VFXSimulationPass->GetPipelineLayout()
            : nullptr;
    }

    void RHISceneRenderer::RegisterVFXCustomGeneration(uint64_t customKey,
                                                       std::shared_ptr<const VFXReadyGeneration> generation) {
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->RegisterCustomGeneration(customKey, std::move(generation));
        }
    }

    void RHISceneRenderer::UnregisterVFXCustomGeneration(uint64_t customKey) {
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->UnregisterCustomGeneration(customKey);
        }
    }

    void RHISceneRenderer::SetClusterLimitsOverrideForTest(std::optional<uint32_t> maxPerCluster,
                                                           std::optional<uint32_t> maxTotalIndices) {
        m_TestClusterMaxPerClusterOverride = maxPerCluster;
        m_TestClusterMaxTotalIndicesOverride = maxTotalIndices;
    }

    bool RHISceneRenderer::GetVFXRootSignatureAuditForTest(uint32_t& outRootConstants,
                                                           uint32_t& outRootDescriptors,
                                                           uint32_t& outDescriptorSets,
                                                           uint32_t& outTotalDwords) const {
        if (!m_VFXTranslucentPass || !m_VFXTranslucentPass->IsInitialized()) {
            return false;
        }
        const auto& audit = m_VFXTranslucentPass->GetReflectionAudit();
        outRootConstants = audit.RootConstantCount;
        outRootDescriptors = audit.RootDescriptorCount;
        outDescriptorSets = audit.DescriptorSetCount;
        outTotalDwords = audit.TotalRootSignatureDwords;
        return audit.Valid;
    }

    uint32_t RHISceneRenderer::GetPhysicalAtmosphereRootSignatureDwords() const {
        return m_PhysicalAtmospherePass ? m_PhysicalAtmospherePass->GetMaxRootSignatureDwords() : 0u;
    }

    uint32_t RHISceneRenderer::GetVolumetricCloudsRootSignatureDwords() const {
        return m_VolumetricCloudPass ? m_VolumetricCloudPass->GetMaxRootSignatureDwords() : 0u;
    }

    bool RHISceneRenderer::HasPublishedDynamicSkyIBL() const {
        return m_PhysicalAtmospherePass && m_PhysicalAtmospherePass->HasPublishedDynamicSkyIBL();
    }

    uint32_t RHISceneRenderer::GetDynamicSkyIBLGeneration() const {
        return m_PhysicalAtmospherePass ? m_PhysicalAtmospherePass->GetDynamicSkyIBLGeneration() : 0u;
    }

    uint32_t RHISceneRenderer::GetDynamicSkyIBLRefreshCount() const {
        return m_PhysicalAtmospherePass ? m_PhysicalAtmospherePass->GetDynamicSkyIBLRefreshCount() : 0u;
    }

    uint32_t RHISceneRenderer::GetDynamicSkyIBLFacesUpdatedLastFrame() const {
        return m_PhysicalAtmospherePass ? m_PhysicalAtmospherePass->GetDynamicSkyIBLFacesUpdatedLastFrame() : 0u;
    }

    void RHISceneRenderer::SetAsyncMaterialGraphCompilation(bool enabled) {
        m_CustomProgramCache.SetAsyncMaterialGraphCompilation(enabled);
    }

    bool RHISceneRenderer::IsAsyncMaterialGraphCompilationEnabled() const {
        return m_CustomProgramCache.IsAsyncMaterialGraphCompilationEnabled();
    }

    AsyncMaterialCompileStats RHISceneRenderer::GetAsyncMaterialCompileStats() const {
        return m_CustomProgramCache.GetAsyncMaterialCompileStats();
    }

    void RHISceneRenderer::WaitForPendingMaterialGraphCompiles() {
        if (m_Device) {
            m_CustomProgramCache.WaitForPendingMaterialGraphCompiles(*m_Device);
        }
    }
}
