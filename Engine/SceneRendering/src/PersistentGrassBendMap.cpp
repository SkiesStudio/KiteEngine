#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Kite {

namespace {
    constexpr uint32_t kMaxGpuBendStamps = 64u;
    constexpr uint32_t kGpuBendRingSlots = 3u;

    struct alignas(16) GrassBendUpdatePushConstants {
        glm::vec2 NewOriginXZ{ 0.0f, 0.0f };
        float CoverageMeters = 64.0f;
        uint32_t Resolution = 512u;
        glm::ivec2 ShiftTexels{ 0, 0 };
        float DecayFactor = 1.0f;
        uint32_t StampCount = 0u;
        uint32_t FullClear = 0u;
        uint32_t Pad0 = 0u;
        uint32_t Pad1 = 0u;
        uint32_t Pad2 = 0u;
    };
    static_assert(sizeof(GrassBendUpdatePushConstants) == 48);

    struct alignas(16) GrassBendStampGPU {
        glm::vec3 Position{ 0.0f };
        float Radius = 0.0f;
        glm::vec3 Velocity{ 0.0f };
        float Strength = 0.0f;
    };
    static_assert(sizeof(GrassBendStampGPU) == 32);
} // namespace

struct PersistentGrassBendMap::GpuState {
    uint64_t DeviceEpoch = 0ull;
    uint32_t Resolution = 0u;
    uint32_t FrontIndex = 0u;
    uint32_t RingIndex = 0u;
    bool NeedsClear = true;
    std::array<std::shared_ptr<RHI::RHITexture>, 2> Textures{};
    std::array<RHI::RHIBuffer, kGpuBendRingSlots> StampBuffers{};
    std::array<GrassBendStampGPU, kMaxGpuBendStamps> StampScratch{};
    RHI::RHIPipelineLayout PipelineLayout;
    RHI::RHIResourceRef<nri::Pipeline> Pipeline;
    RHI::RHIDescriptorPool DescriptorPool;
    std::array<nri::DescriptorSet*, kGpuBendRingSlots * 2u> DescriptorSets{};

    void ResetAll() {
        DescriptorPool.Shutdown();
        Pipeline = nullptr;
        PipelineLayout.Shutdown();
        for (auto& buf : StampBuffers) {
            buf.Shutdown();
        }
        for (auto& tex : Textures) {
            tex.reset();
        }
        DescriptorSets.fill(nullptr);
        DeviceEpoch = 0ull;
        Resolution = 0u;
        FrontIndex = 0u;
        RingIndex = 0u;
        NeedsClear = true;
    }
};

PersistentGrassBendMap::PersistentGrassBendMap() = default;
PersistentGrassBendMap::~PersistentGrassBendMap() {
    Shutdown();
}

bool PersistentGrassBendMap::Init(const PersistentGrassBendMapDesc& desc) {
    Shutdown();
    if (desc.Resolution == 0u || !std::isfinite(desc.CoverageMeters) || desc.CoverageMeters <= 0.0f) {
        return false;
    }
    m_Resolution = std::min<uint32_t>(desc.Resolution, 2048u);
    m_CoverageMeters = desc.CoverageMeters;
    m_RecoveryRate = std::max(0.05f, desc.RecoveryRate);
    m_Texels.assign(static_cast<size_t>(m_Resolution) * m_Resolution, glm::vec2(0.0f));
    m_ScratchTexels.resize(m_Texels.size(), glm::vec2(0.0f));
    m_HalfScratch.resize(m_Texels.size() * 2ull, 0u);
    m_HasOrigin = false;
    m_ContentRevision = 1u;
    return true;
}

void PersistentGrassBendMap::Shutdown() {
    if (m_Gpu) {
        m_Gpu->ResetAll();
        m_Gpu.reset();
    }
    m_Texture.reset();
    m_Texels.clear();
    m_ScratchTexels.clear();
    m_HalfScratch.clear();
    m_Resolution = 0u;
    m_HasOrigin = false;
    m_ContentRevision = 0u;
    m_DeviceEpoch = 0u;
}

void PersistentGrassBendMap::Reset() {
    std::fill(m_Texels.begin(), m_Texels.end(), glm::vec2(0.0f));
    m_HasOrigin = false;
    if (m_Gpu) {
        m_Gpu->NeedsClear = true;
    }
    ++m_ContentRevision;
}

bool PersistentGrassBendMap::ComputeScrollStep(const glm::vec2& centerXZ,
                                             glm::vec2& outSnappedOrigin,
                                             int32_t& outShiftX,
                                             int32_t& outShiftY,
                                             bool& outFullClear) const {
    outShiftX = 0;
    outShiftY = 0;
    outFullClear = false;
    if (m_Resolution == 0u) {
        outSnappedOrigin = m_WorldOriginXZ;
        return false;
    }
    const float texelSize = m_CoverageMeters / static_cast<float>(m_Resolution);
    const glm::vec2 desiredOrigin = centerXZ - glm::vec2(0.5f * m_CoverageMeters);
    outSnappedOrigin = glm::vec2(
        std::floor(desiredOrigin.x / texelSize) * texelSize,
        std::floor(desiredOrigin.y / texelSize) * texelSize);

    if (!m_HasOrigin) {
        outFullClear = true;
        return true;
    }

    outShiftX = static_cast<int32_t>(std::lround((outSnappedOrigin.x - m_WorldOriginXZ.x) / texelSize));
    outShiftY = static_cast<int32_t>(std::lround((outSnappedOrigin.y - m_WorldOriginXZ.y) / texelSize));
    if (outShiftX == 0 && outShiftY == 0) {
        return false;
    }

    const int32_t res = static_cast<int32_t>(m_Resolution);
    if (std::abs(outShiftX) >= res || std::abs(outShiftY) >= res) {
        outFullClear = true;
    }
    return true;
}

void PersistentGrassBendMap::ScrollToCenter(const glm::vec2& centerXZ) {
    if (m_Resolution == 0u) return;
    glm::vec2 snappedOrigin{};
    int32_t shiftX = 0;
    int32_t shiftY = 0;
    bool fullClear = false;
    if (!ComputeScrollStep(centerXZ, snappedOrigin, shiftX, shiftY, fullClear)) {
        return;
    }
    if (!m_HasOrigin) {
        m_WorldOriginXZ = snappedOrigin;
        m_HasOrigin = true;
        return;
    }
    if (fullClear) {
        std::fill(m_Texels.begin(), m_Texels.end(), glm::vec2(0.0f));
        m_WorldOriginXZ = snappedOrigin;
        return;
    }

    const int32_t res = static_cast<int32_t>(m_Resolution);
    std::fill(m_ScratchTexels.begin(), m_ScratchTexels.end(), glm::vec2(0.0f));
    for (int32_t y = 0; y < res; ++y) {
        const int32_t oldY = y + shiftY;
        if (oldY < 0 || oldY >= res) continue;
        for (int32_t x = 0; x < res; ++x) {
            const int32_t oldX = x + shiftX;
            if (oldX < 0 || oldX >= res) continue;
            m_ScratchTexels[static_cast<size_t>(y) * m_Resolution + static_cast<size_t>(x)] =
                m_Texels[static_cast<size_t>(oldY) * m_Resolution + static_cast<size_t>(oldX)];
        }
    }
    m_Texels.swap(m_ScratchTexels);
    m_WorldOriginXZ = snappedOrigin;
}

void PersistentGrassBendMap::Step(const glm::vec2& centerXZ,
                                  float dtSeconds,
                                  std::span<const RenderFoliageBendStamp> stamps,
                                  bool uploadToGPU) {
    if (!IsInitialized()) {
        if (!Init()) return;
    }

    ScrollToCenter(centerXZ);

    const float clampedDt = std::max(0.0f, dtSeconds);
    const float decay = (clampedDt > 0.0f) ? std::exp(-clampedDt * m_RecoveryRate) : 1.0f;
    if (decay != 1.0f) {
        for (glm::vec2& v : m_Texels) {
            v *= decay;
            if (glm::dot(v, v) < 1e-8f) {
                v = glm::vec2(0.0f);
            }
        }
    }

    const float texelSize = m_CoverageMeters / static_cast<float>(m_Resolution);
    const int32_t res = static_cast<int32_t>(m_Resolution);

    for (const auto& stamp : stamps) {
        if (!std::isfinite(stamp.Radius) || stamp.Radius <= 0.01f || stamp.Strength <= 0.0f) {
            continue;
        }
        const float minX = stamp.Position.x - stamp.Radius;
        const float maxX = stamp.Position.x + stamp.Radius;
        const float minZ = stamp.Position.z - stamp.Radius;
        const float maxZ = stamp.Position.z + stamp.Radius;

        const int32_t px0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor((minX - m_WorldOriginXZ.x) / texelSize)));
        const int32_t px1 = std::min<int32_t>(res - 1, static_cast<int32_t>(std::ceil((maxX - m_WorldOriginXZ.x) / texelSize)));
        const int32_t py0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor((minZ - m_WorldOriginXZ.y) / texelSize)));
        const int32_t py1 = std::min<int32_t>(res - 1, static_cast<int32_t>(std::ceil((maxZ - m_WorldOriginXZ.y) / texelSize)));
        if (px0 > px1 || py0 > py1) {
            continue;
        }

        const glm::vec2 velXZ(stamp.Velocity.x, stamp.Velocity.z);
        const float velLen = glm::length(velXZ);
        const glm::vec2 stampCenterXZ(stamp.Position.x, stamp.Position.z);

        for (int32_t py = py0; py <= py1; ++py) {
            const float wz = m_WorldOriginXZ.y + (static_cast<float>(py) + 0.5f) * texelSize;
            for (int32_t px = px0; px <= px1; ++px) {
                const float wx = m_WorldOriginXZ.x + (static_cast<float>(px) + 0.5f) * texelSize;
                const glm::vec2 radial = glm::vec2(wx, wz) - stampCenterXZ;
                const float dist = glm::length(radial);
                if (dist >= stamp.Radius) {
                    continue;
                }
                const float falloff = (1.0f - (dist / stamp.Radius)) * std::clamp(stamp.Strength, 0.0f, 4.0f);
                glm::vec2 dir = (dist > 1e-4f) ? (radial / dist) : glm::vec2(1.0f, 0.0f);
                if (velLen > 0.05f) {
                    const glm::vec2 velDir = velXZ / velLen;
                    dir = glm::normalize(dir * 0.45f + velDir * 0.55f);
                }
                glm::vec2& cell = m_Texels[static_cast<size_t>(py) * m_Resolution + static_cast<size_t>(px)];
                const glm::vec2 candidate = dir * std::min(1.0f, falloff);
                if (glm::dot(candidate, candidate) >= glm::dot(cell, cell)) {
                    cell = candidate;
                } else {
                    cell = glm::clamp(cell + candidate * 0.35f, glm::vec2(-1.0f), glm::vec2(1.0f));
                }
            }
        }
    }

    ++m_ContentRevision;

    if (uploadToGPU && RHI::RHIDevice::Get().CanCreateResources()) {
        const uint64_t epoch = RHI::RHIDevice::Get().GetEpoch();
        if (!m_Texture || !m_Texture->IsValid() || m_DeviceEpoch != epoch ||
            m_Texture->GetWidth() != m_Resolution || m_Texture->GetHeight() != m_Resolution) {
            RHI::RHITextureDesc td = RHI::RHITextureDesc::RenderTarget2D(
                m_Resolution, m_Resolution, RHI::RHITextureFormat::RG16_FLOAT, "PersistentGrassBendMap");
            auto tex = std::make_shared<RHI::RHITexture>();
            if (tex->Init(td)) {
                m_Texture = std::move(tex);
                m_DeviceEpoch = epoch;
            } else {
                m_Texture.reset();
            }
        }
        if (m_Texture && m_Texture->IsValid()) {
            PackRG16FloatTexelsInto(m_HalfScratch);
            const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution);
            const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution, m_Resolution);
            if (rowPitch > 0u && sliceBytes <= std::numeric_limits<uint32_t>::max()) {
                nri::TextureSubresourceUploadDesc sub{};
                sub.slices = m_HalfScratch.data();
                sub.sliceNum = 1u;
                sub.rowPitch = rowPitch;
                sub.slicePitch = static_cast<uint32_t>(sliceBytes);
                nri::TextureUploadDesc upload{};
                upload.texture = m_Texture->GetNative();
                upload.subresources = &sub;
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
                (void)RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u);
            }
        }
    }
}

void PersistentGrassBendMap::PackRG16FloatTexelsInto(std::vector<uint16_t>& out) const {
    const size_t needed = m_Texels.size() * 2ull;
    if (out.size() != needed) {
        out.resize(needed, 0u);
    }
    for (size_t i = 0; i < m_Texels.size(); ++i) {
        out[i * 2ull + 0ull] = glm::packHalf1x16(m_Texels[i].x);
        out[i * 2ull + 1ull] = glm::packHalf1x16(m_Texels[i].y);
    }
}

std::vector<uint16_t> PersistentGrassBendMap::PackRG16FloatTexels() const {
    std::vector<uint16_t> out;
    PackRG16FloatTexelsInto(out);
    return out;
}

bool PersistentGrassBendMap::EnsureGpuResources() {
    auto& device = RHI::RHIDevice::Get();
    if (!device.CanCreateResources() || m_Resolution == 0u) {
        return false;
    }
    const uint64_t epoch = device.GetEpoch();
    if (m_Gpu && m_Gpu->DeviceEpoch == epoch && m_Gpu->Resolution == m_Resolution &&
        m_Gpu->Pipeline && m_Gpu->Textures[0] && m_Gpu->Textures[1]) {
        return true;
    }

    if (!m_Gpu) {
        m_Gpu = std::make_unique<GpuState>();
    } else {
        m_Gpu->ResetAll();
    }

    auto fail = [&]() -> bool {
        m_Gpu->ResetAll();
        return false;
    };

    PackRG16FloatTexelsInto(m_HalfScratch);
    const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution);
    const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution, m_Resolution);
    if (rowPitch == 0u || sliceBytes > std::numeric_limits<uint32_t>::max()) {
        return fail();
    }

    for (uint32_t i = 0u; i < 2u; ++i) {
        RHI::RHITextureDesc td = RHI::RHITextureDesc::StorageTexture2D(
            m_Resolution,
            m_Resolution,
            RHI::RHITextureFormat::RG16_FLOAT,
            i == 0u ? "PersistentGrassBendMap_GPU0" : "PersistentGrassBendMap_GPU1");
        auto tex = std::make_shared<RHI::RHITexture>();
        if (!tex->Init(td) || !tex->GetSRV() || !tex->GetUAV()) {
            return fail();
        }
        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = m_HalfScratch.data();
        sub.sliceNum = 1u;
        sub.rowPitch = rowPitch;
        sub.slicePitch = static_cast<uint32_t>(sliceBytes);
        nri::TextureUploadDesc upload{};
        upload.texture = tex->GetNative();
        upload.subresources = &sub;
        upload.planes = nri::PlaneBits::COLOR;
        upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return fail();
        }
        m_Gpu->Textures[i] = std::move(tex);
    }

    for (uint32_t i = 0u; i < kGpuBendRingSlots; ++i) {
        if (!m_Gpu->StampBuffers[i].Init(RHI::RHIBufferDesc::Structured(
                kMaxGpuBendStamps,
                sizeof(GrassBendStampGPU),
                false,
                RHI::RHIMemoryLocation::HostUpload,
                "PersistentGrassBendMap_Stamps" + std::to_string(i)))) {
            return fail();
        }
    }

    {
        nri::RootConstantDesc rc{};
        rc.registerIndex = 0u;
        rc.size = sizeof(GrassBendUpdatePushConstants);
        rc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc space1Ranges[3]{};
        space1Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        space1Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        space1Ranges[2] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorSetDesc setDesc{};
        setDesc.registerSpace = 1u;
        setDesc.ranges = space1Ranges;
        setDesc.rangeNum = 3u;

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootConstants = &rc;
        pl.rootConstantNum = 1u;
        pl.descriptorSets = &setDesc;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_Gpu->PipelineLayout.Init(pl)) {
            return fail();
        }
    }

    auto& compiler = RHI::RHIShaderCompiler::Get();
    if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
        return fail();
    }
    RHI::LoadedShaderSource loaded;
    std::string loadErr;
    if (!RHI::RHIShaderLibrary::Get().LoadShader("GrassBendMapUpdateCS.hlsl", loaded, &loadErr)) {
        return fail();
    }
    RHI::RHIShaderCompileDesc cd{};
    cd.Source = loaded.Source;
    cd.SourcePath = loaded.VirtualPath;
    cd.IncludeDirs = loaded.IncludeDirs;
    cd.EntryPoint = "CSMain";
    cd.Stage = RHI::RHIShaderStage::Compute;
    cd.Format = (device.GetBackend() == RHI::RHIType::Vulkan)
        ? RHI::RHIShaderFormat::SPIRV
        : RHI::RHIShaderFormat::DXIL;
    cd.ShaderModel = "6_0";
    cd.HLSLVersion = "2021";
    const auto compileRes = compiler.Compile(cd);
    if (!compileRes.Success || !compileRes.Bytecode.IsValid()) {
        return fail();
    }

    m_Gpu->Pipeline = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(
        { &m_Gpu->PipelineLayout, compileRes.Bytecode });
    if (!m_Gpu->Pipeline) {
        return fail();
    }

    RHI::RHIDescriptorPoolDesc poolDesc{};
    poolDesc.MaxDescriptorSets = kGpuBendRingSlots * 2u;
    poolDesc.MaxTextures = kGpuBendRingSlots * 2u;
    poolDesc.MaxStructuredBuffers = kGpuBendRingSlots * 2u;
    poolDesc.MaxStorageTextures = kGpuBendRingSlots * 2u;
    poolDesc.DebugName = "PersistentGrassBendMap_DescriptorPool";
    if (!m_Gpu->DescriptorPool.Init(poolDesc)) {
        return fail();
    }

    for (uint32_t ring = 0u; ring < kGpuBendRingSlots; ++ring) {
        for (uint32_t dstIdx = 0u; dstIdx < 2u; ++dstIdx) {
            const uint32_t srcIdx = 1u - dstIdx;
            const uint32_t flatIdx = ring * 2u + dstIdx;
            nri::DescriptorSet* set = m_Gpu->DescriptorPool.AllocateDescriptorSet(m_Gpu->PipelineLayout, 0u);
            if (!set ||
                !m_Gpu->DescriptorPool.UpdateTexture(set, 0u, 0u, m_Gpu->Textures[srcIdx]->GetSRV()) ||
                !m_Gpu->DescriptorPool.UpdateStructuredBuffer(set, 1u, 0u, m_Gpu->StampBuffers[ring].GetSRV()) ||
                !m_Gpu->DescriptorPool.UpdateStorageTexture(set, 2u, 0u, m_Gpu->Textures[dstIdx]->GetUAV())) {
                return fail();
            }
            m_Gpu->DescriptorSets[flatIdx] = set;
        }
    }

    m_Gpu->DeviceEpoch = epoch;
    m_Gpu->Resolution = m_Resolution;
    m_Gpu->FrontIndex = 0u;
    m_Gpu->RingIndex = 0u;
    m_Gpu->NeedsClear = !m_HasOrigin;
    return true;
}

bool PersistentGrassBendMap::StepGPU(RHI::RHICommandBuffer& cmd,
                                     const glm::vec2& centerXZ,
                                     float dtSeconds,
                                     std::span<const RenderFoliageBendStamp> stamps) {
    if (!cmd.IsRecording()) {
        return false;
    }
    if (!IsInitialized()) {
        if (!Init()) return false;
    }
    if (!EnsureGpuResources()) {
        return false;
    }

    glm::vec2 snappedOrigin = m_WorldOriginXZ;
    int32_t shiftX = 0;
    int32_t shiftY = 0;
    bool fullClear = false;
    const bool moved = ComputeScrollStep(centerXZ, snappedOrigin, shiftX, shiftY, fullClear);
    if (m_Gpu->NeedsClear) {
        fullClear = true;
        m_Gpu->NeedsClear = false;
    }

    const uint32_t stampCount = static_cast<uint32_t>(std::min<size_t>(stamps.size(), kMaxGpuBendStamps));
    for (uint32_t i = 0u; i < stampCount; ++i) {
        m_Gpu->StampScratch[i] = GrassBendStampGPU{
            stamps[i].Position,
            stamps[i].Radius,
            stamps[i].Velocity,
            stamps[i].Strength
        };
    }

    const uint32_t ring = m_Gpu->RingIndex;
    if (stampCount > 0u) {
        if (!m_Gpu->StampBuffers[ring].UpdateData(
                m_Gpu->StampScratch.data(),
                static_cast<uint64_t>(stampCount) * sizeof(GrassBendStampGPU),
                0ull)) {
            return false;
        }
    }

    const uint32_t dstIdx = 1u - m_Gpu->FrontIndex;
    const auto& dstTex = m_Gpu->Textures[dstIdx];
    nri::DescriptorSet* descSet = m_Gpu->DescriptorSets[ring * 2u + dstIdx];
    if (!dstTex || !dstTex->IsValid() || !descSet) {
        return false;
    }

    const float clampedDt = std::max(0.0f, dtSeconds);
    const float decay = (clampedDt > 0.0f) ? std::exp(-clampedDt * m_RecoveryRate) : 1.0f;

    GrassBendUpdatePushConstants push{};
    push.NewOriginXZ = moved ? snappedOrigin : m_WorldOriginXZ;
    push.CoverageMeters = m_CoverageMeters;
    push.Resolution = m_Resolution;
    push.ShiftTexels = glm::ivec2(shiftX, shiftY);
    push.DecayFactor = decay;
    push.StampCount = stampCount;
    push.FullClear = fullClear ? 1u : 0u;

    cmd.TransitionTexture(dstTex->GetNative(), RHI::RHIResourceLayout::ShaderResource, RHI::RHIResourceLayout::ShaderResourceStorage);
    cmd.SetDescriptorPool(m_Gpu->DescriptorPool.GetNative());
    cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Gpu->PipelineLayout);
    cmd.SetPipeline(m_Gpu->Pipeline);
    cmd.SetDescriptorSet(nri::BindPoint::COMPUTE, 0u, descSet);
    cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
    const uint32_t groups = (m_Resolution + 7u) / 8u;
    cmd.Dispatch(groups, groups, 1u);
    cmd.TransitionTexture(dstTex->GetNative(), RHI::RHIResourceLayout::ShaderResourceStorage, RHI::RHIResourceLayout::ShaderResource);

    if (moved) {
        m_WorldOriginXZ = snappedOrigin;
    }
    m_HasOrigin = true;
    m_Gpu->FrontIndex = dstIdx;
    m_Gpu->RingIndex = (ring + 1u) % kGpuBendRingSlots;
    m_Texture = dstTex;
    m_DeviceEpoch = m_Gpu->DeviceEpoch;
    ++m_ContentRevision;
    return true;
}

glm::vec2 PersistentGrassBendMap::SampleBilinear(float worldX, float worldZ) const {
    if (!IsInitialized() || !m_HasOrigin) return glm::vec2(0.0f);
    const float u = (worldX - m_WorldOriginXZ.x) / m_CoverageMeters;
    const float v = (worldZ - m_WorldOriginXZ.y) / m_CoverageMeters;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return glm::vec2(0.0f);

    const float fx = std::clamp(u * static_cast<float>(m_Resolution) - 0.5f, 0.0f, static_cast<float>(m_Resolution - 1u));
    const float fy = std::clamp(v * static_cast<float>(m_Resolution) - 0.5f, 0.0f, static_cast<float>(m_Resolution - 1u));
    const uint32_t x0 = static_cast<uint32_t>(std::floor(fx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(fy));
    const uint32_t x1 = std::min(x0 + 1u, m_Resolution - 1u);
    const uint32_t y1 = std::min(y0 + 1u, m_Resolution - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const glm::vec2 c00 = m_Texels[static_cast<size_t>(y0) * m_Resolution + x0];
    const glm::vec2 c10 = m_Texels[static_cast<size_t>(y0) * m_Resolution + x1];
    const glm::vec2 c01 = m_Texels[static_cast<size_t>(y1) * m_Resolution + x0];
    const glm::vec2 c11 = m_Texels[static_cast<size_t>(y1) * m_Resolution + x1];
    return glm::mix(glm::mix(c00, c10, tx), glm::mix(c01, c11, tx), ty);
}

} // namespace Kite
