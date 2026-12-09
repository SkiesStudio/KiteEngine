#include "WaterSimulationPass.hpp"
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t CountComputeDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasRes = false;
                bool hasSamp = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) {
                        hasSamp = true;
                    } else {
                        hasRes = true;
                    }
                }
                if (hasRes) ++dwords;
                if (hasSamp) ++dwords;
            }
            return dwords;
        }
    } // namespace

    bool WaterSimulationPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_PointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("WaterSimulationPass: Failed to initialize point clamp sampler.");
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelines()) {
            Shutdown();
            return false;
        }

        RHIBufferRingDesc fftCbDesc{};
        fftCbDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIWaterFFTSimConstants), RHIMemoryLocation::HostUpload, "WaterFFTSimCB");
        fftCbDesc.MinSlots = 3u;
        fftCbDesc.MaxSlots = 8u;

        RHIBufferRingDesc wakeCbDesc{};
        wakeCbDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIWaterShallowWaveConstants), RHIMemoryLocation::HostUpload, "WaterShallowWaveCB");
        wakeCbDesc.MinSlots = 3u;
        wakeCbDesc.MaxSlots = 8u;

        if (!m_FFTConstantRing.Init(fftCbDesc) || !m_WakeConstantRing.Init(wakeCbDesc)) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void WaterSimulationPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_PreparedFFTCBuf = nullptr;
        m_PreparedWakeCBuf = nullptr;
        m_ViewTargets.clear();
        m_WakeConstantRing.Shutdown();
        m_FFTConstantRing.Shutdown();
        m_WakeRing.Shutdown();
        m_FFTRing.Shutdown();
        m_WakePipeline = nullptr;
        m_FFTPipeline = nullptr;
        m_WakeLayout.Shutdown();
        m_FFTLayout.Shutdown();
        m_ShallowWaveShader = {};
        m_FFTShader = {};
        m_PointSampler.Shutdown();
        m_FFTRootDwords = 0u;
        m_WakeRootDwords = 0u;
        m_Initialized = false;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::WaterSimulation, 0ull);
    }

    bool WaterSimulationPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    bool WaterSimulationPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path fftPath, swePath;
        std::string fftSrc, sweSrc;
        if (!LoadSceneShaderSource("WaterFFTSpectrumCS.hlsl", fftPath, fftSrc, "WaterSimulationPass FFT") ||
            !LoadSceneShaderSource("WaterShallowWaveCS.hlsl", swePath, sweSrc, "WaterSimulationPass SWE")) {
            return false;
        }
        return CompileSceneShaderEntry(device, fftSrc, fftPath, "CSWaterFFT", RHIShaderStage::Compute,
                   m_FFTShader, "WaterSimulationPass FFT CS") &&
               CompileSceneShaderEntry(device, sweSrc, swePath, "CSShallowWaveStep", RHIShaderStage::Compute,
                   m_ShallowWaveShader, "WaterSimulationPass SWE CS");
    }

    bool WaterSimulationPass::CreatePipelines() {
        // 1. FFT Spectrum pipeline: b0 (space0) + u0..u1 (space2) => 3 DWORDs
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        nri::DescriptorRangeDesc fftUavRange{
            0u, 2u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        nri::DescriptorSetDesc fftSetDesc{ 2u, &fftUavRange, 1u, nri::DescriptorSetBits::NONE };
        nri::PipelineLayoutDesc fftLayoutDesc{};
        fftLayoutDesc.rootRegisterSpace = 0u;
        fftLayoutDesc.rootDescriptors = &rootCB;
        fftLayoutDesc.rootDescriptorNum = 1u;
        fftLayoutDesc.descriptorSets = &fftSetDesc;
        fftLayoutDesc.descriptorSetNum = 1u;
        fftLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        m_FFTRootDwords = CountComputeDwords(fftLayoutDesc);
        if (m_FFTRootDwords > 64u || !m_FFTLayout.Init(fftLayoutDesc)) {
            return false;
        }

        RHIComputePipelineDesc fftPsoDesc{};
        fftPsoDesc.Layout = &m_FFTLayout;
        fftPsoDesc.ComputeShader = m_FFTShader;
        m_FFTPipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(fftPsoDesc);
        if (!m_FFTPipeline) {
            return false;
        }

        RHIDescriptorRingDesc fftRingDesc{};
        fftRingDesc.PoolDesc.MaxDescriptorSets = 8u;
        fftRingDesc.PoolDesc.MaxStorageTextures = 16u;
        fftRingDesc.MinSlots = 3u;
        fftRingDesc.MaxSlots = 8u;
        fftRingDesc.DebugName = "WaterFFTDscRing";
        if (!m_FFTRing.Init(fftRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                auto* s2 = pool.AllocateDescriptorSet(m_FFTLayout, 0u);
                if (!s2) return false;
                outSets.push_back(s2);
                return true;
            })) {
            return false;
        }

        // 2. Shallow-Water Ripple pipeline: b0 (space0) + t0/s0 (space1) + u0 (space2) => 5 DWORDs
        std::array<nri::DescriptorRangeDesc, 2> sweS1Ranges{};
        sweS1Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        sweS1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorRangeDesc sweS2Range{
            0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        std::array<nri::DescriptorSetDesc, 2> sweSets{};
        sweSets[0] = { 1u, sweS1Ranges.data(), static_cast<uint32_t>(sweS1Ranges.size()), nri::DescriptorSetBits::NONE };
        sweSets[1] = { 2u, &sweS2Range, 1u, nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc sweLayoutDesc{};
        sweLayoutDesc.rootRegisterSpace = 0u;
        sweLayoutDesc.rootDescriptors = &rootCB;
        sweLayoutDesc.rootDescriptorNum = 1u;
        sweLayoutDesc.descriptorSets = sweSets.data();
        sweLayoutDesc.descriptorSetNum = static_cast<uint32_t>(sweSets.size());
        sweLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        m_WakeRootDwords = CountComputeDwords(sweLayoutDesc);
        if (m_WakeRootDwords > 64u || !m_WakeLayout.Init(sweLayoutDesc)) {
            return false;
        }

        RHIComputePipelineDesc swePsoDesc{};
        swePsoDesc.Layout = &m_WakeLayout;
        swePsoDesc.ComputeShader = m_ShallowWaveShader;
        m_WakePipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(swePsoDesc);
        if (!m_WakePipeline) {
            return false;
        }

        RHIDescriptorRingDesc sweRingDesc{};
        sweRingDesc.PoolDesc.MaxDescriptorSets = 16u;
        sweRingDesc.PoolDesc.MaxTextures = 8u;
        sweRingDesc.PoolDesc.MaxSamplers = 8u;
        sweRingDesc.PoolDesc.MaxStorageTextures = 8u;
        sweRingDesc.MinSlots = 3u;
        sweRingDesc.MaxSlots = 8u;
        sweRingDesc.DebugName = "WaterSWERing";
        return m_WakeRing.Init(sweRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
            auto* s1 = pool.AllocateDescriptorSet(m_WakeLayout, 0u);
            auto* s2 = pool.AllocateDescriptorSet(m_WakeLayout, 1u);
            if (!s1 || !s2) return false;
            if (!pool.UpdateSampler(s1, 1u, 0u, m_PointSampler.GetNative())) return false;
            outSets.push_back(s1);
            outSets.push_back(s2);
            return true;
        });
    }

    WaterSimulationFrameOutput WaterSimulationPass::EnsureAndPrepareViewTargets(
        uint64_t viewKey,
        uint32_t fftRes,
        uint32_t wakeRes,
        const glm::dvec3& viewOriginD,
        const glm::vec3& cameraRelPos,
        double wakeWorldSpanMeters,
        bool cameraCut,
        bool needFFT,
        bool needWake) {
        WaterSimulationFrameOutput out{};
        if (!m_Initialized) return out;

        const uint64_t curEpoch = RHIDevice::Get().GetEpoch();
        const uint32_t clampedFFT = std::clamp(fftRes, 64u, 512u);
        const uint32_t clampedWake = std::clamp(wakeRes, 128u, 1024u);
        auto& vt = m_ViewTargets[viewKey];

        if (vt.DeviceEpoch != curEpoch) {
            vt.FFTDisplacement.reset();
            vt.FFTNormalJacobian.reset();
            vt.WakeGrid[0].reset();
            vt.WakeGrid[1].reset();
            vt.WakeValid = false;
            vt.HasOrigin = false;
            vt.DeviceEpoch = curEpoch;
        }

        if (needFFT && (!vt.FFTDisplacement || !vt.FFTDisplacement->IsValid() ||
                        !vt.FFTNormalJacobian || !vt.FFTNormalJacobian->IsValid() ||
                        vt.FFTResolution != clampedFFT)) {
            vt.FFTDisplacement = std::make_shared<RHITexture>();
            vt.FFTNormalJacobian = std::make_shared<RHITexture>();
            auto dDesc = RHITextureDesc::StorageTexture2D(
                clampedFFT, clampedFFT, RHITextureFormat::RGBA16_FLOAT, "WaterFFTDisplacement");
            dDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
            auto nDesc = RHITextureDesc::StorageTexture2D(
                clampedFFT, clampedFFT, RHITextureFormat::RGBA16_FLOAT, "WaterFFTNormalJacobian");
            nDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
            if (!vt.FFTDisplacement->Init(dDesc) || !vt.FFTNormalJacobian->Init(nDesc)) {
                vt.FFTDisplacement.reset();
                vt.FFTNormalJacobian.reset();
                return out;
            }
            vt.FFTResolution = clampedFFT;
        }

        if (needWake && (!vt.WakeGrid[0] || !vt.WakeGrid[0]->IsValid() ||
                         !vt.WakeGrid[1] || !vt.WakeGrid[1]->IsValid() ||
                         vt.WakeResolution != clampedWake)) {
            for (uint32_t i = 0u; i < 2u; ++i) {
                vt.WakeGrid[i] = std::make_shared<RHITexture>();
                auto wDesc = RHITextureDesc::StorageTexture2D(
                    clampedWake, clampedWake, RHITextureFormat::RGBA16_FLOAT,
                    i == 0u ? "WaterWakeGridA" : "WaterWakeGridB");
                wDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
                if (!vt.WakeGrid[i]->Init(wDesc)) {
                    vt.WakeGrid[0].reset();
                    vt.WakeGrid[1].reset();
                    return out;
                }
            }
            vt.WakeResolution = clampedWake;
            vt.WakeReadIndex = 0u;
            vt.WakeValid = false;
            vt.HasOrigin = false;
        }

        if (needFFT && vt.FFTDisplacement && vt.FFTNormalJacobian) {
            out.FFTDisplacementTex = vt.FFTDisplacement.get();
            out.FFTNormalJacobianTex = vt.FFTNormalJacobian.get();
        }

        if (needWake && vt.WakeGrid[0] && vt.WakeGrid[1]) {
            const double span = (std::max)(8.0, wakeWorldSpanMeters);
            const double texelSize = span / static_cast<double>(clampedWake);
            const double absCamX = viewOriginD.x + static_cast<double>(cameraRelPos.x);
            const double absCamZ = viewOriginD.z + static_cast<double>(cameraRelPos.z);

            bool resetWake = cameraCut || !vt.WakeValid || !vt.HasOrigin;
            glm::ivec2 scrollDelta{ 0, 0 };
            if (!resetWake) {
                const double dx = std::floor((absCamX - vt.SnappedOriginXZ.x) / texelSize + 0.5);
                const double dz = std::floor((absCamZ - vt.SnappedOriginXZ.y) / texelSize + 0.5);
                if (std::abs(dx) >= static_cast<double>(clampedWake) ||
                    std::abs(dz) >= static_cast<double>(clampedWake)) {
                    resetWake = true;
                } else {
                    scrollDelta = { static_cast<int32_t>(dx), static_cast<int32_t>(dz) };
                    vt.SnappedOriginXZ.x += dx * texelSize;
                    vt.SnappedOriginXZ.y += dz * texelSize;
                }
            }
            if (resetWake) {
                vt.SnappedOriginXZ = {
                    std::floor(absCamX / texelSize) * texelSize,
                    std::floor(absCamZ / texelSize) * texelSize
                };
                vt.HasOrigin = true;
                scrollDelta = { 0, 0 };
            }

            const uint32_t readIdx = vt.WakeReadIndex & 1u;
            const uint32_t writeIdx = vt.WakeValid ? (1u - readIdx) : 0u;
            out.HasPrevWake = vt.WakeValid && !resetWake;
            out.ResetWake = resetWake;
            out.ScrollDeltaTexels = scrollDelta;
            out.WakePrevReadTex = out.HasPrevWake ? vt.WakeGrid[readIdx].get() : nullptr;
            out.WakeWriteTex = vt.WakeGrid[writeIdx].get();
            out.WakeGridOriginRelXZ = {
                static_cast<float>((vt.SnappedOriginXZ.x - viewOriginD.x) - 0.5 * span),
                static_cast<float>((vt.SnappedOriginXZ.y - viewOriginD.z) - 0.5 * span)
            };
            out.WakeGridWorldSpan = static_cast<float>(span);

            vt.WakeReadIndex = writeIdx;
            vt.WakeValid = true;
        }

        uint64_t simBytes = 0ull;
        for (const auto& [k, t] : m_ViewTargets) {
            if (t.FFTDisplacement && t.FFTDisplacement->IsValid()) {
                simBytes += RHI::ComputeTextureSliceSizeBytes(
                    RHITextureFormat::RGBA16_FLOAT, t.FFTDisplacement->GetWidth(), t.FFTDisplacement->GetHeight()) * 2ull;
            }
            for (const auto& wg : t.WakeGrid) {
                if (wg && wg->IsValid()) {
                    simBytes += RHI::ComputeTextureSliceSizeBytes(
                        RHITextureFormat::RGBA16_FLOAT, wg->GetWidth(), wg->GetHeight());
                }
            }
        }
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::WaterSimulation, simBytes);
        return out;
    }

    void WaterSimulationPass::StampCompletion(RHICompletionToken token) {
        if (!token) return;
        m_FFTRing.StampActiveCompletion(token);
        m_WakeRing.StampActiveCompletion(token);
        m_FFTConstantRing.StampActive(token);
        m_WakeConstantRing.StampActive(token);
    }

    RenderPassResult WaterSimulationPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("WaterSimulationPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled || (!m_Frame->RunFFT && !m_Frame->RunWake) || !context.Graph) {
            return { RenderPassStatus::Disabled, "WaterSimulationPass: disabled" };
        }
        return {};
    }

    void WaterSimulationPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& f = *m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        std::vector<RenderGraph::Use> uses;
        if (f.RunFFT) {
            if (f.FFTDisplacementRes != UINT32_MAX) {
                uses.push_back({ f.FFTDisplacementRes, Layout::ShaderResourceStorage, Access::Write });
            }
            if (f.FFTNormalJacobianRes != UINT32_MAX) {
                uses.push_back({ f.FFTNormalJacobianRes, Layout::ShaderResourceStorage, Access::Write });
            }
        }
        if (f.RunWake) {
            if (f.PreparedTargets.HasPrevWake && f.WakeReadRes != UINT32_MAX) {
                uses.push_back({ f.WakeReadRes, Layout::ShaderResource });
            }
            if (f.WakeWriteRes != UINT32_MAX) {
                uses.push_back({ f.WakeWriteRes, Layout::ShaderResourceStorage, Access::Write });
            }
        }
        if (uses.empty()) return;
        const auto queue = f.AllowAsyncCompute ? RenderGraph::PassQueue::AsyncCompute : RenderGraph::PassQueue::Graphics;
        graph.AddPass(GetName(), queue, std::move(uses));
    }

    RenderPassResult WaterSimulationPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("WaterSimulationPass: invalid Prepare state");
        }
        m_Recorder.Reset(&context);
        m_PreparedFFTCBuf = nullptr;
        m_PreparedWakeCBuf = nullptr;
        const auto& f = *m_Frame;

        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || (blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV()))) {
            return RenderPassResult::Failed("WaterSimulationPass: fallback SRV declare failed");
        }

        if (f.RunFFT) {
            RHIBuffer* cb = m_FFTConstantRing.AcquireIdle(sizeof(RHIWaterFFTSimConstants));
            if (!cb || !cb->IsValid() || !cb->GetCBV()) {
                return RenderPassResult::Failed("WaterSimulationPass: FFT constant buffer busy");
            }
            RHIWaterFFTSimConstants c{};
            const float windLen = std::hypot(f.WindXZ.x, f.WindXZ.y);
            c.WindDirAndSpeed = glm::vec4(
                windLen > 1e-4f ? (f.WindXZ.x / windLen) : 0.8f,
                windLen > 1e-4f ? (f.WindXZ.y / windLen) : 0.6f,
                (std::max)(windLen, 0.5f),
                f.SimTime);
            c.CascadeParams = glm::vec4(
                (std::max)(8.0f, f.FFTDomainMeters),
                (std::max)(0.02f, f.PrimarySwellAmp),
                std::clamp(f.PrimaryChoppiness, 0.0f, 1.5f),
                (std::max)(1.5f, f.PrimarySwellWavelength));
            c.GridDimsAndSeeds = glm::uvec4(
                f.PreparedTargets.FFTDisplacementTex ? f.PreparedTargets.FFTDisplacementTex->GetWidth() : 256u,
                16u, 0u, 0u);
            if (!cb->UpdateData(&c, sizeof(c)) || !context.Graph->DeclareRead(GetName(), cb->GetCBV())) {
                return RenderPassResult::Failed("WaterSimulationPass: FFT CBV update/declare failed");
            }
            m_PreparedFFTCBuf = cb;
        }

        if (f.RunWake) {
            RHIBuffer* cb = m_WakeConstantRing.AcquireIdle(sizeof(RHIWaterShallowWaveConstants));
            if (!cb || !cb->IsValid() || !cb->GetCBV()) {
                return RenderPassResult::Failed("WaterSimulationPass: SWE constant buffer busy");
            }
            RHIWaterShallowWaveConstants wc{};
            const uint32_t res = f.PreparedTargets.WakeWriteTex ? f.PreparedTargets.WakeWriteTex->GetWidth() : 512u;
            const float span = (std::max)(8.0f, f.PreparedTargets.WakeGridWorldSpan);
            wc.GridOriginAndSize = glm::vec4(
                f.PreparedTargets.WakeGridOriginRelXZ.x,
                f.PreparedTargets.WakeGridOriginRelXZ.y,
                span,
                1.0f / span);
            uint32_t stampCount = 0u;
            if (f.World && !f.World->WaterWakeStamps.empty()) {
                const uint32_t avail = static_cast<uint32_t>(f.World->WaterWakeStamps.size());
                stampCount = (std::min)(avail, kMaxWaterWakeStampsGPU);
                for (uint32_t s = 0u; s < stampCount; ++s) {
                    const auto& src = f.World->WaterWakeStamps[s];
                    auto& dst = wc.Stamps[s];
                    dst.WorldRelPosXZAndRadius = glm::vec4(
                        src.Position.x,
                        src.Position.z,
                        (std::max)(0.15f, src.RadiusMeters),
                        src.Strength);
                    dst.VelocityXZAndTurbidity = glm::vec4(
                        src.VelocityXZ.x, src.VelocityXZ.y, src.TurbidityDeposit, static_cast<float>(src.Flags));
                }
            }
            wc.ShiftAndGridInfo = glm::ivec4(
                f.PreparedTargets.ScrollDeltaTexels.x,
                f.PreparedTargets.ScrollDeltaTexels.y,
                static_cast<int32_t>(res),
                static_cast<int32_t>(stampCount));
            wc.SimParams = glm::vec4(
                std::clamp(f.DeltaTime, 0.001f, 0.05f),
                0.22f,
                0.015f,
                f.PreparedTargets.ResetWake ? 1.0f : 0.0f);
            wc.BodyBoundsXZ = glm::vec4(-100000.0f, -100000.0f, 100000.0f, 100000.0f);
            if (!cb->UpdateData(&wc, sizeof(wc)) || !context.Graph->DeclareRead(GetName(), cb->GetCBV())) {
                return RenderPassResult::Failed("WaterSimulationPass: SWE CBV update/declare failed");
            }
            m_PreparedWakeCBuf = cb;
        }

        return {};
    }

    RenderPassResult WaterSimulationPass::Record(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("WaterSimulationPass: missing frame binding");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("WaterSimulationPass: BeginPass failed");
        }
        auto& cmd = m_Recorder.Commands();

        if (f.RunFFT && f.PreparedTargets.FFTDisplacementTex && f.PreparedTargets.FFTNormalJacobianTex &&
            m_PreparedFFTCBuf && m_FFTPipeline) {
            if (!m_FFTRing.EnsureIdleSlot(false)) {
                return RenderPassResult::Failed("WaterSimulationPass: FFT descriptor ring busy");
            }
            auto* pool = m_FFTRing.GetActivePool();
            auto* uavSet = m_FFTRing.GetActiveSet(0u);
            const std::array<nri::Descriptor*, 2> uavs{
                f.PreparedTargets.FFTDisplacementTex->GetUAV(),
                f.PreparedTargets.FFTNormalJacobianTex->GetUAV()
            };
            if (!pool || !uavSet || !uavs[0] || !uavs[1] ||
                !pool->UpdateTextureRange(uavSet, 0u, 0u, uavs)) {
                return RenderPassResult::Failed("WaterSimulationPass: FFT UAV update failed");
            }
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_FFTLayout);
            cmd.SetPipeline(m_FFTPipeline);
            cmd.SetRootDescriptor(0u, m_PreparedFFTCBuf->GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, uavSet, nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("WaterSimulationPass: FFT UAV bind failed");
            }
            const uint32_t res = f.PreparedTargets.FFTDisplacementTex->GetWidth();
            cmd.Dispatch((res + 7u) / 8u, (res + 7u) / 8u, 1u);
            if (f.DispatchCount) ++(*f.DispatchCount);
        }

        if (f.RunWake && f.PreparedTargets.WakeWriteTex && m_PreparedWakeCBuf && m_WakePipeline) {
            if (!m_WakeRing.EnsureIdleSlot(false)) {
                return RenderPassResult::Failed("WaterSimulationPass: SWE descriptor ring busy");
            }
            auto* pool = m_WakeRing.GetActivePool();
            auto* srvSet = m_WakeRing.GetActiveSet(0u);
            auto* uavSet = m_WakeRing.GetActiveSet(1u);
            auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
            nri::Descriptor* prevSrv = (f.PreparedTargets.HasPrevWake && f.PreparedTargets.WakePrevReadTex)
                ? f.PreparedTargets.WakePrevReadTex->GetSRV()
                : (blackTex ? blackTex->GetSRV() : nullptr);
            nri::Descriptor* outUav = f.PreparedTargets.WakeWriteTex->GetUAV();
            if (!pool || !srvSet || !uavSet || !prevSrv || !outUav ||
                !pool->UpdateTexture(srvSet, 0u, 0u, prevSrv) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 0u, outUav)) {
                return RenderPassResult::Failed("WaterSimulationPass: SWE descriptor update failed");
            }
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WakeLayout);
            cmd.SetPipeline(m_WakePipeline);
            cmd.SetRootDescriptor(0u, m_PreparedWakeCBuf->GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("WaterSimulationPass: SWE descriptor bind failed");
            }
            const uint32_t res = f.PreparedTargets.WakeWriteTex->GetWidth();
            cmd.Dispatch((res + 7u) / 8u, (res + 7u) / 8u, 1u);
            if (f.DispatchCount) ++(*f.DispatchCount);
        }

        return {};
    }

    void WaterSimulationPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_PreparedFFTCBuf = nullptr;
        m_PreparedWakeCBuf = nullptr;
        m_Frame.reset();
    }

} // namespace Kite::Passes
