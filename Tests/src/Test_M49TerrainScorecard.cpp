#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::TestM49Scorecard {
bool RunCPUChecks();
}

namespace {

using namespace Kite;

struct ScorecardOptions {
    bool CpuOnly = false;
    bool RunGPU = false;
    bool EnableValidation = true;
    bool SoakMode = false;
    bool FramesExplicit = false;
    bool Run1080p = true;
    bool Run1440p = false;
    uint32_t BenchFrames = 8u;
    uint32_t SoakFrames = 30u; // Lean CTest default; use --frames 1000 --soak for Release scorecard
    std::filesystem::path CaptureDir;
};

struct PassTimingSummary {
    double AvgGpuMs = 0.0;
    double AvgCpuMs = 0.0;
    uint32_t Samples = 0u;
};

struct TerrainModeBenchmark {
    std::string Label;
    uint32_t Width = 0u;
    uint32_t Height = 0u;
    double CpuP50Ms = 0.0;
    double CpuP95Ms = 0.0;
    double GpuP50Ms = 0.0;
    double GpuP95Ms = 0.0;
    uint64_t DeformGridBytes = 0ull;
    uint64_t RHITextureBytes = 0ull;
    std::map<std::string, PassTimingSummary> TerrainPasses;
    std::vector<uint32_t> FinalRGBA8;
};

struct BackendScorecardResult {
    bool Executed = false;
    bool Passed = true;
    std::string BackendName;
    std::vector<TerrainModeBenchmark> Runs;
    uint64_t SettledDeformBytes = 0ull;
    uint64_t FinalDeformBytes = 0ull;
    int64_t DeltaDeformBytes = 0ll;
    uint64_t SettledTexBytes = 0ull;
    uint64_t FinalTexBytes = 0ull;
    int64_t DeltaTexBytes = 0ll;
    uint64_t ValidationErrors = 0ull;
};

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

double Percentile(std::vector<double> vals, double pct) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const double pos = std::clamp(pct, 0.0, 1.0) * static_cast<double>(vals.size() - 1u);
    const size_t lo = static_cast<size_t>(pos);
    const size_t hi = (std::min)(lo + 1u, vals.size() - 1u);
    const double frac = pos - static_cast<double>(lo);
    return vals[lo] * (1.0 - frac) + vals[hi] * frac;
}

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t Adler32(const uint8_t* data, size_t size) {
    uint32_t s1 = 1u, s2 = 0u;
    for (size_t i = 0; i < size; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16u) | s1;
}

void AppendBE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* payload, size_t size) {
    AppendBE32(out, static_cast<uint32_t>(size));
    const size_t typeOff = out.size();
    out.insert(out.end(), tag, tag + 4);
    if (size) out.insert(out.end(), payload, payload + size);
    AppendBE32(out, Crc32(out.data() + typeOff, 4 + size));
}

bool WritePngFromRGBA8Words(const std::filesystem::path& path,
                            uint32_t w,
                            uint32_t h,
                            const std::vector<uint32_t>& words) {
    if (!w || !h || words.size() < static_cast<size_t>(w) * h) return false;
    std::error_code ec;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);

    const uint32_t rowBytes = 1u + w * 4u;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(rowBytes) * h);
    for (uint32_t y = 0u; y < h; ++y) {
        raw.push_back(0u);
        for (uint32_t x = 0u; x < w; ++x) {
            const uint32_t px = words[static_cast<size_t>(y) * w + x];
            raw.push_back(static_cast<uint8_t>((px >> 0u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 8u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 16u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 24u) & 0xFFu));
        }
    }

    std::vector<uint8_t> zlib;
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);
    size_t off = 0u;
    while (off < raw.size()) {
        const size_t blk = (std::min<size_t>)(65535u, raw.size() - off);
        const bool last = (off + blk) >= raw.size();
        zlib.push_back(last ? 1u : 0u);
        zlib.push_back(static_cast<uint8_t>(blk & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((blk >> 8u) & 0xFFu));
        const uint16_t nlen = static_cast<uint16_t>(~blk);
        zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + off, raw.begin() + off + blk);
        off += blk;
    }
    AppendBE32(zlib, Adler32(raw.data(), raw.size()));

    static constexpr uint8_t kSig[8]{ 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> png(kSig, kSig + 8);
    std::vector<uint8_t> ihdr;
    AppendBE32(ihdr, w);
    AppendBE32(ihdr, h);
    ihdr.push_back(8u); ihdr.push_back(6u); ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
    AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
    AppendPngChunk(png, "IEND", nullptr, 0u);

    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
    using RHI::RHIResourceLayout;
    switch (layout) {
        case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
        case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
        case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
        case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
        case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
        case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
        case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
        case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
        case nri::Layout::UNDEFINED:
        default:                                    return RHIResourceLayout::Undefined;
    }
}

bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
    if (!tex.IsValid()) return false;
    const uint32_t w = tex.GetWidth();
    const uint32_t h = tex.GetHeight();
    const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
    const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
    const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

    RHI::RHIBuffer rb;
    RHI::RHIBufferDesc rbDesc{};
    rbDesc.Size = bufSize;
    rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
    rbDesc.DebugName = "M49ScoreReadback";
    if (!rb.Init(rbDesc)) return false;

    const auto lease = device.GetResources().AcquireNative(tex.GetNative());
    const auto state = lease
        ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
        : std::nullopt;
    const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

    RHI::RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
    cmd.KeepAlive(tex.AcquireLease());
    cmd.KeepAlive(rb.AcquireLease());
    cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);

    nri::TextureRegionDesc region{};
    region.width = static_cast<nri::Dim_t>(w);
    region.height = static_cast<nri::Dim_t>(h);
    region.depth = 1u;
    nri::TextureDataLayoutDesc dstLayout{};
    dstLayout.rowPitch = rowPitch;
    dstLayout.slicePitch = bufSize;
    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
    cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

    const void* mapped = rb.Map();
    if (!mapped) return false;
    outPixels.resize(static_cast<size_t>(w) * h);
    const auto* srcBytes = static_cast<const uint8_t*>(mapped);
    for (uint32_t y = 0u; y < h; ++y) {
        std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                    srcBytes + static_cast<size_t>(y) * rowPitch,
                    static_cast<size_t>(w) * 4u);
    }
    rb.Unmap();
    return true;
}

double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double mseSum = 0.0;
    for (size_t i = 0u; i < a.size(); ++i) {
        for (int ch = 0; ch < 3; ++ch) {
            const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
            const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
            const double d = va - vb;
            mseSum += d * d;
        }
    }
    const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
    if (mse <= 1e-12) return 100.0;
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

glm::vec3 MeanRectRGB(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                      uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (px.size() < static_cast<size_t>(w) * h) return glm::vec3(0.0f);
    glm::vec3 sum(0.0f);
    uint32_t cnt = 0u;
    x1 = (std::min)(x1, w);
    y1 = (std::min)(y1, h);
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            const uint32_t c = px[static_cast<size_t>(y) * w + x];
            sum.r += static_cast<float>((c >> 0u) & 0xFFu) / 255.0f;
            sum.g += static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
            sum.b += static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
            ++cnt;
        }
    }
    return (cnt > 0u) ? (sum / static_cast<float>(cnt)) : glm::vec3(0.0f);
}

float LumaRGB(const glm::vec3& rgb) noexcept {
    return rgb.r * 0.2126f + rgb.g * 0.7152f + rgb.b * 0.0722f;
}

std::shared_ptr<const RHI::RHITexture> CreateTexFromBytes(RHI::RHIDevice& device,
                                                          const RHI::RHITextureDesc& desc,
                                                          const void* const* layerPtrs,
                                                          const uint32_t* pitches,
                                                          uint32_t layerCount) {
    auto tex = std::make_shared<RHI::RHITexture>();
    if (!tex->Init(desc) || !tex->IsValid() || !tex->GetSRV()) return nullptr;
    std::vector<nri::TextureSubresourceUploadDesc> subs(layerCount);
    for (uint32_t l = 0u; l < layerCount; ++l) {
        subs[l].slices = layerPtrs[l];
        subs[l].sliceNum = 1u;
        subs[l].rowPitch = pitches[l];
        subs[l].slicePitch = static_cast<uint32_t>(pitches[l]) * desc.Height;
    }
    nri::TextureUploadDesc up{};
    up.texture = tex->GetNative();
    up.subresources = subs.data();
    up.planes = nri::PlaneBits::COLOR;
    up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
    if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) return nullptr;
    device.GetResources().DefineViewAccess(tex->GetSRV(), nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
    return tex;
}

BackendScorecardResult RunBackendScorecard(RHI::RHIType backend, const ScorecardOptions& opts) {
    BackendScorecardResult res{};
    res.BackendName = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
    const char* tag = res.BackendName.c_str();

    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
        std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

    auto& device = RHI::RHIDevice::Get();
    RHI::RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = backend;
    devDesc.AllowFallback = false;
    devDesc.Headless = true;
    devDesc.EnableValidation = opts.EnableValidation;
    if (!device.Init(devDesc)) {
        std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
        return res;
    }
    struct DevGuard {
        ~DevGuard() {
            RHI::RHIBindlessRegistry::Get().Shutdown();
            RHI::RHIPipelineCache::Get().Clear();
            RHI::RHIDevice::Get().Shutdown();
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
        }
    } devGuard;

    res.Executed = true;
    const uint64_t valStart = RHI::GetRHIValidationErrorCount();

    RHISceneRenderer renderer;
    if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
        res.Passed = false;
        return res;
    }
    struct RenGuard {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer* Ren = nullptr;
        ~RenGuard() {
            if (Dev) Dev->WaitIdle();
            if (Ren) Ren->Shutdown();
        }
    } renGuard{ &device, &renderer };

    // Build 2048x2048 R16_UNORM GPU Heightfield representing a 32 km x 32 km landscape around camera LWC origin
    constexpr uint32_t kAtlasDim = 2048u;
    constexpr float kWorldSpan = 32768.0f;
    constexpr float kSpacing = kWorldSpan / static_cast<float>(kAtlasDim - 1u);
    constexpr float kMinH = -24.0f;
    constexpr float kMaxH = 140.0f;
    std::vector<uint16_t> hmR16(static_cast<size_t>(kAtlasDim) * kAtlasDim);
    std::vector<uint8_t> sp0Bytes(static_cast<size_t>(kAtlasDim) * kAtlasDim * 4u, 0u);
    std::vector<uint8_t> sp1Bytes(static_cast<size_t>(kAtlasDim) * kAtlasDim * 4u, 0u);

    for (uint32_t z = 0u; z < kAtlasDim; ++z) {
        for (uint32_t x = 0u; x < kAtlasDim; ++x) {
            const float wx = (static_cast<float>(x) - static_cast<float>(kAtlasDim) * 0.5f) * kSpacing;
            const float wz = (static_cast<float>(z) - static_cast<float>(kAtlasDim) * 0.5f) * kSpacing;
            const float ridge = 14.0f * std::sin(wx * 0.018f) * std::cos(wz * 0.016f) +
                                28.0f * std::exp(-((wx - 80.0f) * (wx - 80.0f) + (wz - 90.0f) * (wz - 90.0f)) / 9500.0f);
            const float valley = -6.0f * std::exp(-(wx * wx + (wz + 35.0f) * (wz + 35.0f)) / 2400.0f);
            const float h = std::clamp(ridge + valley + 6.0f, kMinH, kMaxH);
            const double norm = (static_cast<double>(h - kMinH)) / static_cast<double>(kMaxH - kMinH);
            hmR16[static_cast<size_t>(z) * kAtlasDim + x] = static_cast<uint16_t>(std::llround(std::clamp(norm, 0.0, 1.0) * 65535.0));

            const size_t sOff = (static_cast<size_t>(z) * kAtlasDim + x) * 4u;
            if (h > 26.0f) sp0Bytes[sOff + 3u] = 255u;
            else if (h > 14.0f) sp0Bytes[sOff + 2u] = 255u;
            else if (h < 1.5f) sp1Bytes[sOff + 1u] = 255u;
            else sp0Bytes[sOff + 0u] = 255u;
        }
    }

    auto make2D = [](uint32_t w, uint32_t h, RHI::RHITextureFormat fmt, const char* n) {
        RHI::RHITextureDesc d{};
        d.Width = w; d.Height = h; d.MipLevels = 1u; d.ArrayLayers = 1u;
        d.SampleCount = 1u; d.Format = fmt; d.Usage = RHI::RHITextureUsage::ShaderResource; d.DebugName = n;
        return d;
    };
    const uint32_t pitchHM = kAtlasDim * 2u;
    const void* ptrHM = hmR16.data();
    auto hmTex = CreateTexFromBytes(device, make2D(kAtlasDim, kAtlasDim, RHI::RHITextureFormat::R16_UNORM, "M49ScoreHM"), &ptrHM, &pitchHM, 1u);
    const uint32_t pitchSp = kAtlasDim * 4u;
    const void* ptrS0 = sp0Bytes.data();
    const void* ptrS1 = sp1Bytes.data();
    auto sp0Tex = CreateTexFromBytes(device, make2D(kAtlasDim, kAtlasDim, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreS0"), &ptrS0, &pitchSp, 1u);
    auto sp1Tex = CreateTexFromBytes(device, make2D(kAtlasDim, kAtlasDim, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreS1"), &ptrS1, &pitchSp, 1u);

    std::vector<uint8_t> holeZero(256u * 256u, 0u);
    const uint32_t pitchHole = 256u;
    const void* ptrHole = holeZero.data();
    auto holeTex = CreateTexFromBytes(device, make2D(256u, 256u, RHI::RHITextureFormat::R8_UNORM, "M49ScoreHole"), &ptrHole, &pitchHole, 1u);

    constexpr uint32_t kMatSize = 16u;
    constexpr uint32_t kLayers = 8u;
    const std::array<std::array<uint8_t, 4>, 8> kLayerCols{{
        { 58, 138, 52, 255 }, { 114, 86, 56, 255 }, { 126, 120, 114, 255 }, { 228, 234, 242, 255 },
        { 148, 144, 136, 255 }, { 188, 162, 108, 255 }, { 92, 86, 82, 255 }, { 48, 116, 44, 255 }
    }};
    std::array<std::vector<uint8_t>, kLayers> albL, nrmL, ormL;
    std::array<const void*, kLayers> albP{}, nrmP{}, ormP{};
    std::array<uint32_t, kLayers> matPitches{};
    for (uint32_t l = 0u; l < kLayers; ++l) {
        albL[l].resize(kMatSize * kMatSize * 4u);
        nrmL[l].resize(kMatSize * kMatSize * 4u);
        ormL[l].resize(kMatSize * kMatSize * 4u);
        for (uint32_t p = 0u; p < kMatSize * kMatSize; ++p) {
            std::memcpy(&albL[l][p * 4u], kLayerCols[l].data(), 4u);
            nrmL[l][p * 4u + 0u] = 128u; nrmL[l][p * 4u + 1u] = 128u;
            nrmL[l][p * 4u + 2u] = 255u; nrmL[l][p * 4u + 3u] = 255u;
            ormL[l][p * 4u + 0u] = 255u; ormL[l][p * 4u + 1u] = 210u;
            ormL[l][p * 4u + 2u] = 0u;   ormL[l][p * 4u + 3u] = 128u;
        }
        albP[l] = albL[l].data();
        nrmP[l] = nrmL[l].data();
        ormP[l] = ormL[l].data();
        matPitches[l] = kMatSize * 4u;
    }
    auto albArr = CreateTexFromBytes(device, RHI::RHITextureDesc::Texture2DArray(kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreAlb"), albP.data(), matPitches.data(), kLayers);
    auto nrmArr = CreateTexFromBytes(device, RHI::RHITextureDesc::Texture2DArray(kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreNrm"), nrmP.data(), matPitches.data(), kLayers);
    auto ormArr = CreateTexFromBytes(device, RHI::RHITextureDesc::Texture2DArray(kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreORM"), ormP.data(), matPitches.data(), kLayers);

    if (!Check(hmTex && sp0Tex && sp1Tex && holeTex && albArr && nrmArr && ormArr,
               std::string(tag) + ": Failed allocating 32km R16_UNORM terrain clipmap GPU textures")) {
        res.Passed = false;
        return res;
    }

    auto buildWorld = [&](uint32_t frameIdx) {
        RenderWorld w{};
        w.HasViewOrigin = true;
        w.ViewOriginD = { 8192.0, 0.0, -4096.0 };
        w.PrevSceneTime = static_cast<float>(frameIdx) * 0.016f;
        w.SceneTime = static_cast<float>(frameIdx + 1u) * 0.016f;

        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.78f, 0.42f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 3.6f;
        sun.AmbientIntensity = 0.40f;
        sun.CastsShadows = false;
        w.DirectionalLight = sun;

        RenderTerrainClipmap tc{};
        tc.OwnerId = 1ull;
        tc.ClipmapId = 1ull;
        tc.ContentRevision = 1ull;
        tc.Flags = RenderTerrainClipmapFlagVisible | RenderTerrainClipmapFlagCastsShadows | RenderTerrainClipmapFlagEnableAsyncDeform;
        tc.ClipmapRings = 8u;
        tc.AbsOriginD = w.ViewOriginD + glm::dvec3(-kWorldSpan * 0.5, 0.0, -kWorldSpan * 0.5);
        tc.Position = glm::vec3(-kWorldSpan * 0.5f, 0.0f, -kWorldSpan * 0.5f);
        tc.BoundsMin = { 0.0f, kMinH, 0.0f };
        tc.BoundsMax = { kWorldSpan, kMaxH, kWorldSpan };
        tc.SpacingMeters = kSpacing;
        tc.BaseCellMeters = 0.5f;
        tc.ClipmapRadiusMeters = kWorldSpan * 0.5f;
        tc.MinHeightMeters = kMinH;
        tc.MaxHeightMeters = kMaxH;
        tc.AtlasTexWidth = kAtlasDim;
        tc.AtlasTexHeight = kAtlasDim;
        tc.DeformGridMeters = 256.0f;
        tc.DeformResolution = 1024u;
        tc.LayerCount = kLayers;
        tc.HeightmapAtlasTex = hmTex;
        tc.Splat0AtlasTex = sp0Tex;
        tc.Splat1AtlasTex = sp1Tex;
        tc.HoleMaskTex = holeTex;
        tc.AlbedoArrayTex = albArr;
        tc.NormalArrayTex = nrmArr;
        tc.ORMArrayTex = ormArr;
        w.TerrainClipmaps.push_back(std::move(tc));

        // 64 crater stamps + 16 moving vehicle wheel track stamps inside active 256x256m toroidal deform grid
        for (uint32_t c = 0u; c < 64u; ++c) {
            RenderTerrainDeformStamp st{};
            st.OwnerId = 1ull;
            st.StampId = 100ull + c;
            st.Position = { -42.0f + static_cast<float>(c % 8u) * 12.0f, 0.0f, 4.0f + static_cast<float>(c / 8u) * 10.0f };
            st.PrevPosition = st.Position;
            st.RadiusMeters = 3.2f;
            st.DepthDeltaMeters = -1.45f;
            st.RimHeightMeters = 0.30f;
            st.ScorchOrMudFactor = 0.92f;
            st.Kind = RenderTerrainDeformKind::Crater;
            st.Flags = 3u;
            w.TerrainDeformStamps.push_back(st);
        }
        const float driveOffset = static_cast<float>(frameIdx) * 0.12f;
        for (uint32_t v = 0u; v < 16u; ++v) {
            RenderTerrainDeformStamp st{};
            st.OwnerId = 1ull;
            st.StampId = 500ull + v;
            const float x = -30.0f + static_cast<float>(v) * 4.0f;
            const float z = -18.0f + driveOffset;
            st.PrevPosition = { x, 0.0f, z - 4.0f };
            st.Position = { x, 0.0f, z };
            st.RadiusMeters = 0.85f;
            st.DepthDeltaMeters = -0.22f;
            st.RimHeightMeters = 0.07f;
            st.ScorchOrMudFactor = 0.85f;
            st.Kind = RenderTerrainDeformKind::WheelTrack;
            st.Flags = 2u;
            w.TerrainDeformStamps.push_back(st);
        }
        return w;
    };

    const glm::dvec3 kViewOriginD{ 8192.0, 0.0, -4096.0 };
    auto lookAtCam = [&](uint32_t w, uint32_t h, glm::vec3 eye, glm::vec3 center) {
        PerspectiveCamera cam(60.0f, static_cast<float>(w) / static_cast<float>(h), 0.1f, 2500.0f);
        const glm::mat4 worldMat = glm::inverse(glm::lookAt(eye, center, { 0.0f, 1.0f, 0.0f }));
        cam.SetWorldTransformD(worldMat, kViewOriginD + glm::dvec3(eye));
        return cam;
    };

    SceneRenderSettings baseCfg = Kite::TestSupport::MakeMinimalRenderSettings();
    baseCfg.EnableToneMapping = true;
    baseCfg.EnablePhysicalAtmosphere = true;
    baseCfg.EnableAsyncCompute = true;
    baseCfg.TerrainQuality = TerrainQualityTier::High;
    baseCfg.QualityPreset = RenderQualityPreset::High;

    auto runResBenchmark = [&](uint32_t width, uint32_t height, const std::string& label, bool captureFinal) {
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(width, height, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) || !dep.Init(RHI::RHITextureDesc::DepthStencil2D(width, height, RHI::RHITextureFormat::D32_FLOAT, "M49ScoreDep"))) {
            res.Passed = false;
            return;
        }
        const PerspectiveCamera cam = lookAtCam(width, height, { 0.0f, 30.0f, -40.0f }, { 0.0f, 6.0f, 38.0f });
        for (uint32_t warm = 0u; warm < 3u; ++warm) {
            RenderWorld world = buildWorld(warm);
            renderer.RenderWorldView(world, cam, &col, &dep, baseCfg, nullptr, {}, warm == 0u);
            device.WaitIdle();
        }

        TerrainModeBenchmark run{};
        run.Label = label;
        run.Width = width;
        run.Height = height;
        std::vector<double> cpuSamples, gpuSamples;
        const uint32_t evalFrames = (std::max)(4u, opts.BenchFrames);
        for (uint32_t f = 0u; f < evalFrames; ++f) {
            RenderWorld world = buildWorld(f + 3u);
            renderer.RenderWorldView(world, cam, &col, &dep, baseCfg, nullptr, {}, false);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": render failed in " + label);
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            double frameCpu = 0.0;
            for (const auto& p : diag.Passes) {
                frameCpu += p.CPUTimeMilliseconds;
                if (p.Name.rfind("Terrain", 0) == 0 && p.Status == DiagnosticStatus::Success) {
                    auto& acc = run.TerrainPasses[p.Name];
                    acc.AvgCpuMs += p.CPUTimeMilliseconds;
                    acc.AvgGpuMs += p.GPUTimeMilliseconds;
                    acc.Samples += 1u;
                }
            }
            cpuSamples.push_back(frameCpu);
            gpuSamples.push_back(diag.GPUTimeMilliseconds > 0.0 ? diag.GPUTimeMilliseconds : frameCpu);
        }
        run.CpuP50Ms = Percentile(cpuSamples, 0.50);
        run.CpuP95Ms = Percentile(cpuSamples, 0.95);
        run.GpuP50Ms = Percentile(gpuSamples, 0.50);
        run.GpuP95Ms = Percentile(gpuSamples, 0.95);
        for (auto& [pName, acc] : run.TerrainPasses) {
            if (acc.Samples > 0u) {
                acc.AvgCpuMs /= static_cast<double>(acc.Samples);
                acc.AvgGpuMs /= static_cast<double>(acc.Samples);
            }
        }
        run.DeformGridBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TerrainDeformGrid).CurrentBytes;
        run.RHITextureBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
        res.Passed &= Check(run.DeformGridBytes > 0ull, std::string(tag) + ": TerrainDeformGrid telemetry must be non-zero");

        if (captureFinal) {
            res.Passed &= Check(ReadbackRGBA8Texture(device, col, run.FinalRGBA8),
                                std::string(tag) + ": readback failed for " + label);
            if (!opts.CaptureDir.empty() && backend == RHI::RHIType::Vulkan) {
                (void)WritePngFromRGBA8Words(opts.CaptureDir / ("m49_" + label + ".png"), width, height, run.FinalRGBA8);
            }
        }
        std::cout << "[BENCH] " << tag << " " << label << " (" << width << "x" << height
                  << ") GPU p50=" << std::fixed << std::setprecision(3) << run.GpuP50Ms
                  << " ms p95=" << run.GpuP95Ms << " ms | CPU p50=" << run.CpuP50Ms
                  << " ms | DeformVRAM=" << (run.DeformGridBytes / 1024ull) << " KB\n";
        for (const auto& [pName, acc] : run.TerrainPasses) {
            std::cout << "   pass " << pName << ": gpu=" << acc.AvgGpuMs << " ms cpu=" << acc.AvgCpuMs << " ms\n";
        }
        res.Runs.push_back(std::move(run));
        col.Shutdown();
        dep.Shutdown();
    };

    if (opts.Run1080p) runResBenchmark(1920u, 1080u, "1080p_High", true);
    if (opts.Run1440p) runResBenchmark(2560u, 1440u, "1440p_High", true);

    // 2. All 5 TerrainDebugViewModes + TerrainQualityTier Low..Ultra verification & PNG captures
    {
        constexpr uint32_t kW = 640u, kH = 360u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M49ScoreDbgCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M49ScoreDbgDep"))) {
            const PerspectiveCamera cam = lookAtCam(kW, kH, { 0.0f, 34.0f, -42.0f }, { 0.0f, 6.0f, 38.0f });
            const TerrainDebugViewMode modes[] = {
                TerrainDebugViewMode::HeightmapAtlas,
                TerrainDebugViewMode::ClipmapLOD,
                TerrainDebugViewMode::DeformDelta,
                TerrainDebugViewMode::MudScorchMask,
                TerrainDebugViewMode::StagingRingUtilization
            };
            for (const auto dm : modes) {
                SceneRenderSettings dCfg = baseCfg;
                dCfg.TerrainDebugView = dm;
                RenderWorld w = buildWorld(10u);
                renderer.RenderWorldView(w, cam, &col, &dep, dCfg, nullptr, {}, dm == TerrainDebugViewMode::HeightmapAtlas);
                device.WaitIdle();
                std::vector<uint32_t> px;
                if (ReadbackRGBA8Texture(device, col, px)) {
                    const float luma = LumaRGB(MeanRectRGB(px, kW, kH, 4u, 4u, kW - 4u, kH - 4u));
                    res.Passed &= Check(luma > 0.005f, std::string(tag) + ": TerrainDebugViewMode non-black check failed");
                    if (!opts.CaptureDir.empty() && backend == RHI::RHIType::Vulkan) {
                        std::string mName = TerrainDebugViewModeName(dm);
                        std::replace(mName.begin(), mName.end(), ' ', '_');
                        std::replace(mName.begin(), mName.end(), '&', '_');
                        (void)WritePngFromRGBA8Words(opts.CaptureDir / ("m49_debug_" + mName + ".png"), kW, kH, px);
                    }
                }
            }
            for (uint32_t q = 0u; q < kTerrainQualityTierCount; ++q) {
                SceneRenderSettings qCfg = baseCfg;
                qCfg.TerrainQuality = static_cast<TerrainQualityTier>(q);
                RenderWorld w = buildWorld(20u + q);
                renderer.RenderWorldView(w, cam, &col, &dep, qCfg, nullptr, {}, q == 0u);
                device.WaitIdle();
                res.Passed &= Check(renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + ": TerrainQualityTier render failed");
            }
            col.Shutdown();
            dep.Shutdown();
        }
    }

    // 3. Zero-leak Soak Loop (--frames 1000 --soak in Release scorecard, 30 lean CTest default)
    {
        const uint32_t soakW = opts.Run1440p ? 1920u : 1280u;
        const uint32_t soakH = opts.Run1440p ? 1080u : 720u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(soakW, soakH, RHI::RHITextureFormat::RGBA8_UNORM, "M49SoakCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(soakW, soakH, RHI::RHITextureFormat::D32_FLOAT, "M49SoakDep"))) {
            const PerspectiveCamera cam = lookAtCam(soakW, soakH, { 0.0f, 28.0f, -45.0f }, { 0.0f, 6.0f, 55.0f });
            const uint32_t warmup = (std::min<uint32_t>)(8u, opts.SoakFrames / 4u + 1u);
            for (uint32_t f = 0u; f < opts.SoakFrames + warmup; ++f) {
                RenderWorld w = buildWorld(f);
                renderer.RenderWorldView(w, cam, &col, &dep, baseCfg, nullptr, {}, f == 0u);
                if ((f % 16u) == 0u) device.WaitIdle();
                if (f == warmup) {
                    res.SettledDeformBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TerrainDeformGrid).CurrentBytes;
                    res.SettledTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
                }
            }
            device.WaitIdle();
            res.FinalDeformBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TerrainDeformGrid).CurrentBytes;
            res.FinalTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
            res.DeltaDeformBytes = static_cast<int64_t>(res.FinalDeformBytes) - static_cast<int64_t>(res.SettledDeformBytes);
            res.DeltaTexBytes = static_cast<int64_t>(res.FinalTexBytes) - static_cast<int64_t>(res.SettledTexBytes);
            std::cout << "[SOAK] " << tag << " frames=" << opts.SoakFrames
                      << " deltaDeformBytes=" << res.DeltaDeformBytes
                      << " deltaTexBytes=" << res.DeltaTexBytes << "\n";
            res.Passed &= Check(res.DeltaDeformBytes == 0ll && res.DeltaTexBytes <= 65536ll,
                                std::string(tag) + ": Terrain clipmap/deform soak leaked GPU memory");
            col.Shutdown();
            dep.Shutdown();
        }
    }

    if (opts.EnableValidation) {
        res.ValidationErrors = RHI::GetRHIValidationErrorCount() - valStart;
        res.Passed &= Check(res.ValidationErrors == 0ull,
                            std::string(tag) + ": RHI validation errors=" + std::to_string(res.ValidationErrors));
    }
    return res;
}

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    bool resExplicit = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") opts.CpuOnly = true;
        else if (arg == "--gpu") opts.RunGPU = true;
        else if (arg == "--no-validation") opts.EnableValidation = false;
        else if (arg == "--soak") opts.SoakMode = true;
        else if (arg == "--frames" && i + 1 < argc) {
            opts.SoakFrames = static_cast<uint32_t>((std::max)(1, std::stoi(argv[++i])));
            opts.FramesExplicit = true;
        } else if (arg == "--res" && i + 1 < argc) {
            const std::string r = argv[++i];
            resExplicit = true;
            if (r == "1080p") { opts.Run1080p = true; opts.Run1440p = false; }
            else if (r == "1440p") { opts.Run1080p = false; opts.Run1440p = true; }
            else if (r == "both") { opts.Run1080p = true; opts.Run1440p = true; }
        } else if (arg == "--capture-dir" && i + 1 < argc) {
            opts.CaptureDir = argv[++i];
        }
    }
    if (!opts.CpuOnly && !opts.RunGPU) {
        opts.CpuOnly = true;
        opts.RunGPU = true;
    }
    if (opts.SoakMode && !opts.FramesExplicit) opts.SoakFrames = 1000u;
    if (opts.SoakMode || opts.SoakFrames >= 100u) {
        opts.BenchFrames = 32u;
        if (!resExplicit) {
            opts.Run1080p = true;
            opts.Run1440p = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (opts.CpuOnly || opts.RunGPU) {
        ok &= Kite::TestM49Scorecard::RunCPUChecks();
    }
    if (opts.RunGPU) {
        const BackendScorecardResult dx = RunBackendScorecard(RHI::RHIType::Direct3D12, opts);
        const BackendScorecardResult vk = RunBackendScorecard(RHI::RHIType::Vulkan, opts);
        ok &= dx.Passed && vk.Passed;

        if (dx.Executed && vk.Executed && dx.Runs.size() == vk.Runs.size()) {
            for (size_t i = 0u; i < dx.Runs.size(); ++i) {
                const double psnr = ComputePSNRRGBA8(dx.Runs[i].FinalRGBA8, vk.Runs[i].FinalRGBA8);
                ok &= Check(psnr >= 45.0,
                            "M49 GPU Terrain parity [" + dx.Runs[i].Label + "]: D3D12 vs Vulkan PSNR=" +
                            std::to_string(psnr) + " dB (expected >= 45 dB)");
                std::cout << "[PARITY] " << dx.Runs[i].Label << " D3D12 vs Vulkan PSNR = "
                          << std::fixed << std::setprecision(3) << psnr << " dB\n";
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM49TerrainScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM49TerrainScorecardTests PASSED\n";
    return 0;
}

