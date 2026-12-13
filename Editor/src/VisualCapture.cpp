#include "VisualCapture.hpp"
#include "EditorLayer.hpp"
#include <Kite/Application.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/MaterialFrameTrace.hpp>
#include <Kite/MaterialGeometryCapture.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/ApplicationUI.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Layer.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneUISystem.hpp>
#include <Kite/ScriptCompiler.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace Kite {
namespace {

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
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
    const size_t typeOffset = out.size();
    out.insert(out.end(), tag, tag + 4);
    if (size) out.insert(out.end(), payload, payload + size);
    const uint32_t crc = Crc32(out.data() + typeOffset, 4 + size);
    AppendBE32(out, crc);
}

bool WritePngRGBA8(const std::filesystem::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba8) {
    if (!width || !height || rgba8.size() < size_t(width) * height * 4u) return false;
    std::error_code ec;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);

    const size_t stride = size_t(width) * 4u;
    const size_t rawSize = size_t(height) * (1u + stride);
    std::vector<uint8_t> raw(rawSize);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* dst = raw.data() + size_t(y) * (1u + stride);
        dst[0] = 0;
        std::memcpy(dst + 1, rgba8.data() + size_t(y) * stride, stride);
    }

    std::vector<uint8_t> zlib;
    zlib.reserve(rawSize + (rawSize / 65535u + 1u) * 5u + 6u);
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);
    size_t offset = 0;
    while (offset < rawSize) {
        const size_t block = std::min<size_t>(65535u, rawSize - offset);
        const bool last = (offset + block == rawSize);
        zlib.push_back(last ? 0x01u : 0x00u);
        zlib.push_back(static_cast<uint8_t>(block & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((block >> 8u) & 0xFFu));
        const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(block));
        zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.data() + offset, raw.data() + offset + block);
        offset += block;
    }
    AppendBE32(zlib, Adler32(raw.data(), raw.size()));

    std::vector<uint8_t> png;
    static constexpr uint8_t kSig[8] = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    png.insert(png.end(), kSig, kSig + 8);
    std::vector<uint8_t> ihdr;
    AppendBE32(ihdr, width);
    AppendBE32(ihdr, height);
    ihdr.push_back(8u);  // bit depth
    ihdr.push_back(6u);  // RGBA
    ihdr.push_back(0u);  // compression
    ihdr.push_back(0u);  // filter
    ihdr.push_back(0u);  // interlace
    AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
    AppendPngChunk(png, "IEND", nullptr, 0);

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    file.close();
    return file.good();
}

float HalfToFloat(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16u;
    const uint32_t exp = (h >> 10u) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) bits = sign;
        else {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0) { m <<= 1u; --e; }
            m &= 0x03FFu;
            bits = sign | (static_cast<uint32_t>(e + 127) << 23u) | (m << 13u);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | (static_cast<uint32_t>(exp + 112u) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

uint8_t FloatToUNorm8(float v) {
    if (!std::isfinite(v)) return 255u;
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

bool CaptureTextureRGBA8(RHI::RHITexture* texture, uint32_t& outW, uint32_t& outH,
                         std::vector<uint8_t>& outRgba8, std::string& outStats) {
    using namespace RHI;
    if (!texture || !texture->IsValid() || !texture->GetWidth() || !texture->GetHeight()) return false;
    ImGuiLayer::DrainActiveRenderWorker();
    bool captured = false;
    auto run = [&] {
        auto& device = RHIDevice::Get();
        if (!device.CanSubmit() || !device.WaitIdle()) return;
        const auto fmt = texture->GetFormat();
        const uint32_t bpp = (fmt == RHITextureFormat::RGBA16_FLOAT) ? 8u
                           : (fmt == RHITextureFormat::RGBA8_UNORM || fmt == RHITextureFormat::RGBA8_SRGB || fmt == RHITextureFormat::BGRA8_UNORM) ? 4u : 0u;
        if (!bpp) return;

        outW = texture->GetWidth();
        outH = texture->GetHeight();
        const auto& limits = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        auto align = [](uint64_t n, uint32_t a) { return a ? (n + a - 1) / a * a : n; };
        const uint64_t rowPitch = align(uint64_t(outW) * bpp, limits.uploadBufferTextureRow);
        const uint64_t slicePitch = align(rowPitch * outH, limits.uploadBufferTextureSlice);
        if (!rowPitch || !slicePitch || rowPitch > (std::numeric_limits<uint32_t>::max)()) return;

        RHIBufferDesc desc; desc.Size = slicePitch; desc.MemoryLocation = RHIMemoryLocation::HostReadback; desc.DebugName = "VisualViewportReadback";
        RHIBuffer readback; RHICommandBuffer cmd;
        if (!readback.Init(desc) || !cmd.Init() || !cmd.Begin()) return;
        nri::TextureDataLayoutDesc layout{}; layout.rowPitch = static_cast<uint32_t>(rowPitch); layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{}; region.width = static_cast<nri::Dim_t>(outW); region.height = static_cast<nri::Dim_t>(outH); region.depth = 1;
        cmd.TransitionTexture(texture->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *texture->GetNative(), region);
        cmd.TransitionTexture(texture->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit()) return;
        if (!device.WaitForCompletion(device.GetLastSubmittedToken())) return;

        const auto* mapped = static_cast<const uint8_t*>(readback.Map());
        if (!mapped) return;
        outRgba8.resize(size_t(outW) * outH * 4u);
        size_t nonFinite = 0, nonBlack = 0;
        float minVal = std::numeric_limits<float>::max(), maxVal = std::numeric_limits<float>::lowest();
        double sumLuma = 0.0;

        for (uint32_t y = 0; y < outH; ++y) {
            const uint8_t* srcRow = mapped + y * rowPitch;
            uint8_t* dstRow = outRgba8.data() + size_t(y) * outW * 4u;
            if (fmt == RHITextureFormat::RGBA16_FLOAT) {
                for (uint32_t x = 0; x < outW; ++x) {
                    const uint16_t* h = reinterpret_cast<const uint16_t*>(srcRow + size_t(x) * 8u);
                    const float r = HalfToFloat(h[0]), g = HalfToFloat(h[1]), b = HalfToFloat(h[2]);
                    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) ++nonFinite;
                    else {
                        minVal = std::min({minVal, r, g, b});
                        maxVal = std::max({maxVal, r, g, b});
                        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                        sumLuma += luma;
                        if (luma > 1e-4) ++nonBlack;
                    }
                    dstRow[x * 4u + 0u] = FloatToUNorm8(r);
                    dstRow[x * 4u + 1u] = FloatToUNorm8(g);
                    dstRow[x * 4u + 2u] = FloatToUNorm8(b);
                    dstRow[x * 4u + 3u] = 255u;
                }
            } else {
                const bool isBGRA = (fmt == RHITextureFormat::BGRA8_UNORM);
                for (uint32_t x = 0; x < outW; ++x) {
                    const uint8_t r = srcRow[x * 4u + (isBGRA ? 2u : 0u)];
                    const uint8_t g = srcRow[x * 4u + 1u];
                    const uint8_t b = srcRow[x * 4u + (isBGRA ? 0u : 2u)];
                    dstRow[x * 4u + 0u] = r; dstRow[x * 4u + 1u] = g; dstRow[x * 4u + 2u] = b; dstRow[x * 4u + 3u] = 255u;
                    const float rf = r / 255.0f, gf = g / 255.0f, bf = b / 255.0f;
                    minVal = std::min({minVal, rf, gf, bf}); maxVal = std::max({maxVal, rf, gf, bf});
                    const double luma = 0.2126 * rf + 0.7152 * gf + 0.0722 * bf;
                    sumLuma += luma;
                    if (r || g || b) ++nonBlack;
                }
            }
        }
        readback.Unmap();
        const double meanLuma = outW && outH ? sumLuma / (double(outW) * outH) : 0.0;
        std::ostringstream ss;
        ss << "size=" << outW << "x" << outH << " nonFinite=" << nonFinite << " nonBlack=" << nonBlack
           << " min=" << minVal << " max=" << maxVal << " meanLuma=" << meanLuma;
        outStats = ss.str();
        captured = (nonFinite == 0);
    };
    if (!ImGuiLayer::ExecuteOnActiveOwnerThread(run)) {
        run();
    }
    return captured;
}

class VisualCaptureLayer final : public Layer {
public:
    VisualCaptureLayer(std::shared_ptr<EditorLayer> editor, std::filesystem::path planPath, bool& completed)
        : Layer("VisualCaptureLayer"), m_Editor(std::move(editor)), m_PlanPath(std::move(planPath)),
          m_Completed(completed) {
        LoadPlan();
    }

    void OnUpdate(Timestep) override {
        ProcessImmediateCommands();
    }

    void OnImGuiRender() override {
        if (m_Completed) return;
#if KITE_ENABLE_PROFILER
        if (m_Trace && !m_Trace->Full()) {
            m_Trace->Record(Application::Get().GetProfilerFrameIndex(), RenderService::Get().GetLastFrameDiagnostics());
        }
#endif
        if (m_CaptureStatus) {
            if (*m_CaptureStatus == CaptureStatus::WriteFailed)
                throw std::runtime_error("VisualCapture: failed writing Editor PNG to " + m_CapturePath.string());
            if (*m_CaptureStatus == CaptureStatus::Pending) {
                if (--m_CaptureFramesRemaining == 0)
                    throw std::runtime_error("VisualCapture: no Editor frame readback for " + m_CapturePath.string());
                return;
            }
            m_CaptureStatus.reset();
        }
        if (m_WaitFrames > 0) {
            --m_WaitFrames;
            if (m_WaitFrames > 0) return;
        }
        // Check once we are ready to execute a frame-capture or assertion command
        while (m_Cursor < m_Commands.size()) {
            const auto& cmd = m_Commands[m_Cursor];
            if (!IsRenderPhaseCommand(cmd.Op)) break;
            ++m_Cursor;
            if (cmd.Op == "wait") {
                m_WaitFrames = std::max(1, std::stoi(cmd.Args));
                return;
            }
            if (cmd.Op == "capture_editor") {
                const auto outPath = ResolveOutput(cmd.Args);
                auto* rc = Application::Get().GetRenderContext();
                if (!rc) throw std::runtime_error("VisualCapture: missing ApplicationRenderContext");
                m_CapturePath = outPath;
                m_CaptureStatus = std::make_shared<CaptureStatus>(CaptureStatus::Pending);
                m_CaptureFramesRemaining = 8;
                rc->RequestNextFrameCapture([outPath, status = m_CaptureStatus](uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba8) {
                    if (!WritePngRGBA8(outPath, w, h, rgba8)) {
                        *status = CaptureStatus::WriteFailed;
                        return;
                    }
                    *status = CaptureStatus::Saved;
                    KITE_INFO("VISUAL_CAPTURE_EDITOR path={0} size={1}x{2}", outPath.string(), w, h);
                });
                m_WaitFrames = 1;
                return;
            }
            if (cmd.Op == "capture_depth") {
                auto* vp = m_Editor->GetRHIViewport();
                MaterialGeometryCapture depth;
                bool read = false;
                auto capture = [&] {
                    read = vp && vp->IsValid() && vp->GetDepthTexture() &&
                        depth.Read(RenderService::Get(), *vp->GetDepthTexture(), false);
                };
                if (!ImGuiLayer::ExecuteOnActiveOwnerThread(capture)) capture();
                if (!read || depth.Depth.empty())
                    throw std::runtime_error("VisualCapture: missing single-sample D32 depth");
                std::ofstream file(ResolveOutput(cmd.Args), std::ios::binary);
                file.write(reinterpret_cast<const char*>(depth.Depth.data()), depth.Depth.size()*sizeof(float));
                file.close();
                if (!file) throw std::runtime_error("VisualCapture: depth write failed");
                KITE_INFO("VISUAL_DEPTH path={} size={}x{}", cmd.Args, depth.Width, depth.Height);
                continue;
            }
            if (cmd.Op == "capture_material") {
                std::istringstream args(cmd.Args);
                std::string panel, file;
                if (!(args >> panel >> file)) throw std::runtime_error("capture_material expects <panel> <file>");
                RHI::RHITexture* tex = nullptr;
                const EffectiveRouteReport* route = nullptr;
                if (panel == "studio") {
                    auto& studio = m_Editor->GetMaterialGraphStudioPanel();
                    if (studio.GetLastPreviewRenderResult().Success) {
                        tex = studio.GetPreviewColorTexture();
                        route = &studio.GetLastPreviewEffectiveRoute();
                    }
                } else if (panel == "instance") {
                    auto& instance = m_Editor->InstancePanelForCapture();
                    if (instance.IsResolvedValid() && instance.GetLastPreviewRenderResult().Success) {
                        tex = instance.GetPreviewColorTexture();
                        route = &instance.GetLastPreviewRenderResult().EffectiveRoute;
                    }
                } else if (panel == "asset") {
                    auto& asset = m_Editor->AssetPanelForCapture();
                    auto* vp = asset.GetRHIViewport();
                    if (vp && vp->IsValid() && asset.HasAsset() && asset.PreviewMapsPresent()) {
                        tex = vp->GetColorTexture();
                        route = &asset.GetLastEffectiveRoute();
                    }
                }
                uint32_t w = 0, h = 0;
                std::vector<uint8_t> rgba;
                std::string stats;
                if (!tex || !route || !CaptureTextureRGBA8(tex, w, h, rgba, stats) ||
                    !WritePngRGBA8(ResolveOutput(file), w, h, rgba))
                    throw std::runtime_error("VisualCapture: no valid preview for " + panel + " " + file);
                KITE_INFO("VISUAL_MATERIAL panel={} file={} geometry={} shadows={} {}", panel, file,
                          route->EffectiveGeometryRoute, route->EffectiveShadowRoute, stats);
                continue;
            }
            if (cmd.Op == "capture_viewport") {
                const auto outPath = ResolveOutput(cmd.Args);
                auto* vp = m_Editor->GetRHIViewport();
                if (!vp || !vp->IsValid() || !vp->GetColorTexture())
                    throw std::runtime_error("VisualCapture: missing RHIViewport color texture");
                uint32_t w = 0, h = 0; std::vector<uint8_t> rgba8; std::string stats;
                if (!CaptureTextureRGBA8(vp->GetColorTexture(), w, h, rgba8, stats))
                    throw std::runtime_error("VisualCapture: CaptureTextureRGBA8 failed for " + outPath.string());
                if (!WritePngRGBA8(outPath, w, h, rgba8))
                    throw std::runtime_error("VisualCapture: failed writing Viewport PNG to " + outPath.string());
                KITE_INFO("VISUAL_CAPTURE_VIEWPORT path={0} {1}", outPath.string(), stats);
                continue;
            }
            if (cmd.Op == "designer_capture_preview") {
                const auto outPath = ResolveOutput(cmd.Args);
                auto* tex = m_Editor->GetCanvasDesignerPanel().GetRHIPreviewTexture();
                if (!tex || !tex->IsValid())
                    throw std::runtime_error("VisualCapture: missing CanvasDesigner RHI preview texture");
                uint32_t w = 0, h = 0; std::vector<uint8_t> rgba8; std::string stats;
                if (!CaptureTextureRGBA8(tex, w, h, rgba8, stats))
                    throw std::runtime_error("VisualCapture: CaptureTextureRGBA8 failed for designer preview " + outPath.string());
                if (!WritePngRGBA8(outPath, w, h, rgba8))
                    throw std::runtime_error("VisualCapture: failed writing Designer preview PNG to " + outPath.string());
                KITE_INFO("VISUAL_CAPTURE_DESIGNER_PREVIEW path={0} {1}", outPath.string(), stats);
                continue;
            }
            if (cmd.Op == "vfx_capture_preview") {
                const auto outPath = ResolveOutput(cmd.Args);
                auto* vp = m_Editor->GetVFXStudioPanel().GetRHIViewport();
                if (!vp || !vp->IsValid() || !vp->GetColorTexture())
                    throw std::runtime_error("VisualCapture: missing VFXStudio RHI preview viewport");
                uint32_t w = 0, h = 0; std::vector<uint8_t> rgba8; std::string stats;
                if (!CaptureTextureRGBA8(vp->GetColorTexture(), w, h, rgba8, stats))
                    throw std::runtime_error("VisualCapture: CaptureTextureRGBA8 failed for VFX preview " + PathToUtf8(outPath));
                if (!WritePngRGBA8(outPath, w, h, rgba8))
                    throw std::runtime_error("VisualCapture: failed writing VFX preview PNG to " + PathToUtf8(outPath));
                KITE_INFO("VISUAL_CAPTURE_VFX_PREVIEW path={0} {1}", PathToUtf8(outPath), stats);
                continue;
            }
            if (cmd.Op == "ui_click_node") {
                const auto& scene = m_Editor->GetActiveScene();
                auto* vp = m_Editor->GetRHIViewport();
                if (!scene || !vp || !vp->IsValid())
                    throw std::runtime_error("VisualCapture: ui_click_node requires active scene & RHI viewport");
                const glm::vec2 vpSize(static_cast<float>(vp->GetWidth()), static_cast<float>(vp->GetHeight()));
                auto canvases = SceneUISystem::CollectSortedCanvases(*scene, vpSize, { 0.0f, 0.0f }, 1.0f, true, false);
                glm::vec2 clickVpPos{ -1.0f, -1.0f };
                bool foundNode = false;
                for (auto& entry : canvases) {
                    if (!entry.Comp || !entry.Comp->Instance) continue;
                    entry.Comp->Instance->UpdateLayout(entry.Mapping);
                    if (const auto* node = entry.Comp->Instance->FindNodeByID(cmd.Args)) {
                        const glm::vec2 logicalCenter{
                            node->ComputedRect.X + node->ComputedRect.Width * 0.5f,
                            node->ComputedRect.Y + node->ComputedRect.Height * 0.5f
                        };
                        clickVpPos = entry.Mapping.LogicalToViewport(logicalCenter);
                        foundNode = true;
                        break;
                    }
                }
                if (!foundNode)
                    throw std::runtime_error("VisualCapture: ui_click_node could not find node ID: " + cmd.Args);
                std::vector<PendingSceneUIAction> queue;
                SceneUIPointerState pressState;
                pressState.ViewportPos = clickVpPos;
                pressState.PointerInsideViewport = true;
                pressState.MouseDown = true;
                pressState.MouseJustPressed = true;
                SceneUISystem::ProcessInputAndQueueActions(*scene, pressState, vpSize, 1.0f, queue, true, false);
                SceneUIPointerState releaseState;
                releaseState.ViewportPos = clickVpPos;
                releaseState.PointerInsideViewport = true;
                releaseState.MouseDown = false;
                releaseState.MouseJustReleased = true;
                const auto res = SceneUISystem::ProcessInputAndQueueActions(*scene, releaseState, vpSize, 1.0f, queue, true, false);
                const size_t drained = SceneUISystem::DrainUIActions(*scene, queue);
                KITE_INFO("VISUAL_CAPTURE_UI_CLICK node={0} consumed={1} drained={2}", cmd.Args, res.ConsumedPointer, drained);
                if (!res.ConsumedPointer || drained == 0)
                    throw std::runtime_error("VisualCapture: ui_click_node did not trigger action on " + cmd.Args);
                m_WaitFrames = 2;
                return;
            }
            if (cmd.Op == "ui_nav") {
                const auto& scene = m_Editor->GetActiveScene();
                auto* vp = m_Editor->GetRHIViewport();
                if (!scene || !vp || !vp->IsValid())
                    throw std::runtime_error("VisualCapture: ui_nav requires active scene & RHI viewport");
                const glm::vec2 vpSize(static_cast<float>(vp->GetWidth()), static_cast<float>(vp->GetHeight()));
                std::vector<PendingSceneUIAction> queue;
                SceneUIPointerState navState;
                navState.PointerInsideViewport = true;
                if (cmd.Args == "Up") navState.NavUp = true;
                else if (cmd.Args == "Down") navState.NavDown = true;
                else if (cmd.Args == "Left") navState.NavLeft = true;
                else if (cmd.Args == "Right") navState.NavRight = true;
                else if (cmd.Args == "Activate") navState.NavActivate = true;
                else throw std::runtime_error("VisualCapture: unknown ui_nav arg: " + cmd.Args);
                const auto res = SceneUISystem::ProcessInputAndQueueActions(*scene, navState, vpSize, 1.0f, queue, true, false);
                const size_t drained = SceneUISystem::DrainUIActions(*scene, queue);
                KITE_INFO("VISUAL_CAPTURE_UI_NAV dir={0} handled={1} drained={2}", cmd.Args, res.HandledKeyboardNav, drained);
                if (!res.HandledKeyboardNav)
                    throw std::runtime_error("VisualCapture: ui_nav did not handle " + cmd.Args);
                m_WaitFrames = 2;
                return;
            }
            if (cmd.Op == "log_perf") {
                const auto diag = RenderService::Get().GetLastFrameDiagnostics();
                const auto stats = m_Editor->GetPerfOverlayStatsForTest();
                KITE_INFO("PERF_BREAKDOWN vsync={0} fps={1:.1f} frameMs={2:.2f} appCpuMs={3:.2f} renderCpuMs={4:.2f} renderGpuMs={5:.2f} (valid={6}) cpuPct={7:.0f} gpuPct={8:.0f} gpuTemp={9:.0f}C ram={10}/{11}MB vram={12}/{13}MB threads={14} cfg={15:.2f} decl={16:.2f} prep={17:.2f} ({18}) comp={19:.2f} rec={20:.2f} ({21}) fin={22:.2f} mqAsync={23} batches={24} waits={25} passes={26} draws={27}",
                          Application::Get().GetWindow().IsVSync() ? 1 : 0,
                          stats.DisplayFps, stats.DisplayFrameMs, stats.FrameCpuMs,
                          diag.TotalCPUTimeMilliseconds, diag.GPUTimeMilliseconds,
                          static_cast<int>(diag.GPUValidity), stats.CpuPercent, stats.GpuPercent,
                          stats.HasGpuTempC ? stats.GpuTempC : -1.0f,
                          stats.HasRamInfo ? (stats.RamUsedBytes / (1024ull * 1024ull)) : 0ull,
                          stats.HasRamInfo ? (stats.RamTotalBytes / (1024ull * 1024ull)) : 0ull,
                          stats.HasVramInfo ? (stats.VramUsedBytes / (1024ull * 1024ull)) : 0ull,
                          stats.HasVramInfo ? (stats.VramTotalBytes / (1024ull * 1024ull)) : 0ull,
                          stats.ThreadCpuPercents.size(),
                          diag.SchedulerConfigureMs, diag.SchedulerDeclareMs,
                          diag.SchedulerPrepareMs, diag.SlowestPreparePass,
                          diag.SchedulerCompileMs, diag.SchedulerRecordMs, diag.SlowestRecordPass,
                          diag.SchedulerFinalizeMs,
                          diag.MultiQueueTelemetry.AsyncComputeUsed ? 1 : 0,
                          diag.MultiQueueTelemetry.AsyncComputeBatchCount,
                          diag.MultiQueueTelemetry.CrossQueueFenceWaits,
                          diag.Passes.size(), diag.DrawCalls);
                for (const auto& p : diag.Passes) {
                    if (p.CPUTimeMilliseconds >= 0.015 || p.GPUTimeMilliseconds >= 0.015) {
                        KITE_INFO("  PASS [{0}] cpu={1:.3f}ms gpu={2:.3f}ms draws={3} disp={4}",
                                  p.Name, p.CPUTimeMilliseconds, p.GPUTimeMilliseconds, p.DrawCalls, p.Dispatches);
                    }
                }
#if KITE_ENABLE_PROFILER
                const auto recFrames = ProfilerSession::Get().GetRecentFrames(3);
                if (!recFrames.empty()) {
                    const auto& lf = recFrames.back();
                    KITE_INFO("  APP_FRAME #{0} totalCpuMs={1:.2f} scopes={2}", lf.FrameIndex, lf.TotalCPUMs, lf.Scopes.size());
                    for (const auto& sc : lf.Scopes) {
                        const double ms = static_cast<double>(sc.DurationNs) * 1e-6;
                        if (ms >= 0.15) {
                            KITE_INFO("    SCOPE [{0}] depth={1} tid={2} ms={3:.3f}", sc.Name ? sc.Name : "", sc.Depth, sc.ThreadId, ms);
                        }
                    }
                }
#endif
                continue;
            }
            if (cmd.Op == "assert_no_errors") {
                size_t infos = 0, warns = 0, errs = 0;
                m_Editor->GetConsoleCounts(infos, warns, errs);
                const auto failedViews = m_Editor->GetFailedViewCount();
                const auto okViews = m_Editor->GetSuccessfulViewCount();
                KITE_INFO("VISUAL_CONSOLE infos={0} warnings={1} errors={2} okViews={3} failedViews={4}",
                          infos, warns, errs, okViews, failedViews);
                if (errs != 0 || failedViews != 0 || okViews == 0)
                    throw std::runtime_error("VisualCapture: console errors or failed views detected");
                continue;
            }
            if (cmd.Op == "quit") {
#if KITE_ENABLE_PROFILER
                if (m_Trace && !m_Trace->Save(m_OutputBase / "trace"))
                    throw std::runtime_error("VisualCapture: incomplete material trace (raw samples retained)");
#endif
                m_Completed = true;
                Application::Get().Close();
                return;
            }
        }
        if (m_Cursor >= m_Commands.size()) {
            m_Completed = true;
            Application::Get().Close();
        }
    }

private:
    enum class CaptureStatus { Pending, Saved, WriteFailed };
    struct Command { std::string Op, Args; };
    std::shared_ptr<EditorLayer> m_Editor;
    std::filesystem::path m_PlanPath, m_OutputBase;
#if KITE_ENABLE_PROFILER
    std::unique_ptr<MaterialFrameTrace> m_Trace;
#endif
    std::vector<Command> m_Commands;
    size_t m_Cursor = 0;
    int m_WaitFrames = 2;
    std::filesystem::path m_CapturePath;
    std::shared_ptr<CaptureStatus> m_CaptureStatus;
    unsigned m_CaptureFramesRemaining = 0;
    bool m_WaitingScriptCompile = false;
    bool& m_Completed;

    static bool IsRenderPhaseCommand(const std::string& op) {
        return op == "capture_material" || op == "capture_depth" ||
               op == "wait" || op == "capture_editor" || op == "capture_viewport" ||
               op == "designer_capture_preview" || op == "vfx_capture_preview" ||
               op == "ui_click_node" || op == "ui_nav" ||
               op == "log_perf" || op == "assert_no_errors" || op == "quit";
    }

    void LoadPlan() {
        std::ifstream in(m_PlanPath);
        if (!in) throw std::runtime_error("VisualCapture: cannot open capture plan " + m_PlanPath.string());
        m_OutputBase = m_PlanPath.parent_path();
        std::string line;
        while (std::getline(in, line)) {
            const auto trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;
            const auto sp = trimmed.find_first_of(" \t");
            if (sp == std::string::npos) m_Commands.push_back({trimmed, ""});
            else m_Commands.push_back({trimmed.substr(0, sp), Trim(trimmed.substr(sp + 1))});
        }
    }

    std::filesystem::path ResolveOutput(const std::string& raw) const {
        std::filesystem::path p(raw);
        return p.is_absolute() ? p : (m_OutputBase / p);
    }

    void ProcessImmediateCommands() {
        if (m_Completed) return;
        if (m_WaitingScriptCompile) {
            if (ScriptCompiler::Get().IsCompiling()) return;
            m_WaitingScriptCompile = false;
            if (auto active = m_Editor->GetActiveScene()) {
                ScriptHotReloadManager::Get().Reload(active, false);
            }
            m_WaitFrames = 2;
            return;
        }
        if (m_WaitFrames > 0 || m_CaptureStatus) return;
        while (m_Cursor < m_Commands.size()) {
            const auto& cmd = m_Commands[m_Cursor];
            if (IsRenderPhaseCommand(cmd.Op)) break;
            ++m_Cursor;
            if (cmd.Op == "m52_begin") {
#if KITE_ENABLE_PROFILER
                auto* vp = m_Editor->GetRHIViewport();
                if (!vp || m_Trace) throw std::runtime_error("VisualCapture: invalid trace start");
                m_Trace = std::make_unique<MaterialFrameTrace>(std::stoul(cmd.Args), vp->GetWidth(),
                    vp->GetHeight(), Application::Get().GetWindow().IsVSync());
#else
                throw std::runtime_error("VisualCapture: trace requires KITE_ENABLE_PROFILER");
#endif
            } else if (cmd.Op == "output_dir") {
                m_OutputBase = ResolveOutput(cmd.Args);
            } else if (cmd.Op == "scene") {
                auto p = std::filesystem::path(cmd.Args);
                if (!p.is_absolute()) {
                    auto relAsset = FileSystem::ResolveAssetPath(p);
                    if (std::filesystem::exists(relAsset)) p = relAsset;
                    else p = m_PlanPath.parent_path() / p;
                }
                m_Editor->OpenScene(p);
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "camera" || cmd.Op == "camera_continuous") {
                std::istringstream ss(cmd.Args);
                float px = 0, py = 0, pz = 0, pitch = 0, yaw = 0;
                if (!(ss >> px >> py >> pz >> pitch >> yaw))
                    throw std::runtime_error("VisualCapture: invalid camera args: " + cmd.Args);
                m_Editor->SetCameraPose({px, py, pz}, {pitch, yaw, 0.0f}, cmd.Op == "camera");
            } else if (cmd.Op == "fx") {
                EditorLayer::RenderFXOverride fx;
                std::istringstream ss(cmd.Args);
                std::string tok;
                while (ss >> tok) {
                    const auto eq = tok.find('=');
                    if (eq == std::string::npos) continue;
                    const auto k = tok.substr(0, eq);
                    const auto v = tok.substr(eq + 1);
                    auto asBool = [&] { return v == "1" || v == "true" || v == "on"; };
                    if (k == "shadows") fx.Shadows = asBool();
                    else if (k == "ssr") fx.SSR = asBool();
                    else if (k == "planar") fx.Planar = asBool();
                    else if (k == "gtao") fx.GTAO = asBool();
                    else if (k == "contact") fx.Contact = asBool();
                    else if (k == "bloom") fx.Bloom = asBool();
                    else if (k == "autoexp") fx.AutoExposure = asBool();
                    else if (k == "ddgi") fx.DDGI = asBool();
                    else if (k == "taa") fx.TAA = asBool();
                    else if (k == "sss") fx.SSS = asBool();
                    else if (k == "async_compute") fx.AsyncCompute = asBool();
                    else if (k == "msaa") fx.MSAA = std::stoi(v);
                    else if (k == "hdr") fx.HDRViewport = asBool();
                    else if (k == "popup") fx.PinRenderFXPopup = asBool();
                    else if (k == "hiz") fx.HiZLevel = std::stoi(v);
                    else if (k == "atmo_debug") fx.AtmoDebugView = std::stoi(v);
                    else if (k == "water") fx.EnableWater = asBool();
                    else if (k == "water_quality") fx.WaterQuality = std::clamp(std::stoi(v), 0, 3);
                    else if (k == "water_debug") fx.WaterDebugView = std::clamp(std::stoi(v), 0, 6);
                    else if (k == "terrain_quality") fx.TerrainQuality = std::clamp(std::stoi(v), 0, 3);
                    else if (k == "terrain_debug") fx.TerrainDebugView = std::clamp(std::stoi(v), 0, 5);
                    else if (k == "fog_quality") fx.FogQuality = std::stoi(v);
        else if (k == "quality_preset") {
            RenderQualityPreset p = RenderQualityPreset::Custom;
            if (ParseRenderQualityPreset(v, p)) fx.QualityPreset = static_cast<int>(p);
            else fx.QualityPreset = std::clamp(std::stoi(v), 0, 4);
        }
                    else if (k == "fog_temporal") fx.FogTemporalWeight = std::stof(v);
                    else if (k == "fog") fx.FogOverride = (v == "scene") ? -1 : (asBool() ? 1 : 0);
                    else if (k == "skybox") fx.Skybox = asBool();
                    else if (k == "tonemapping") fx.ToneMapping = asBool();
                    else if (k == "tonemap_mode") fx.ToneMappingMode = std::stoi(v);
                    else if (k == "exposure") fx.Exposure = std::stof(v);
                    else if (k == "fxaa") fx.FXAA = asBool();
                    else if (k == "planar_scale") fx.PlanarScale = std::stof(v);
                    else if (k == "probe_max_probes") fx.ProbeMaxProbes = std::stoi(v);
                    else if (k == "probe_max_faces") fx.ProbeMaxFaces = std::stoi(v);
                    else if (k == "raytracing" || k == "rt") fx.RayTracing = asBool();
                    else if (k == "rt_shadows") fx.RTShadows = asBool();
                    else if (k == "rt_reflections") fx.RTReflections = asBool();
                    else if (k == "rt_fallback") fx.RTForceFallback = asBool();
                    else if (k == "rt_samples") fx.RTShadowSamples = std::stoi(v);
                    else if (k == "ssr_backend") fx.SSRBackend = (v == "rt" || v == "1") ? 1 : 0;
                    else if (k == "rt_max_dist") fx.RayTracingMaxDistance = std::stof(v);
                    else if (k == "rt_debug") fx.RTDebugView = std::stoi(v);
                    else if (k == "rt_preset") {
                        RayTracingQualityPreset rtp = RayTracingQualityPreset::Off;
                        if (ParseRayTracingPreset(v, rtp)) fx.RTQualityPreset = static_cast<int>(rtp);
                        else fx.RTQualityPreset = std::clamp(std::stoi(v), 0, 4);
                    }
                }
                m_Editor->ApplyRenderFXOverride(fx);
            } else if (cmd.Op == "play") {
                m_Editor->OnScenePlay();
            } else if (cmd.Op == "pause") {
                m_Editor->OnScenePause();
            } else if (cmd.Op == "stop") {
                m_Editor->OnSceneStop();
            } else if (cmd.Op == "eject") {
                m_Editor->SetGameCameraEjected(cmd.Args == "1" || cmd.Args == "true");
            } else if (cmd.Op == "select_entity") {
                if (!m_Editor->SelectEntityByName(cmd.Args))
                    throw std::runtime_error("VisualCapture: entity not found: " + cmd.Args);
            } else if (cmd.Op == "select_asset") {
                if (!m_Editor->SelectAssetByPath(cmd.Args))
                    throw std::runtime_error("VisualCapture: asset not found: " + cmd.Args);
            } else if (cmd.Op == "preview_mesh") {
                if (cmd.Args == "sphere") m_Editor->SetPreviewMesh(PreviewMeshType::Sphere);
                else if (cmd.Args == "cube") m_Editor->SetPreviewMesh(PreviewMeshType::Cube);
                else if (cmd.Args == "cylinder") m_Editor->SetPreviewMesh(PreviewMeshType::Cylinder);
                else if (cmd.Args == "plane") m_Editor->SetPreviewMesh(PreviewMeshType::Plane);
            } else if (cmd.Op == "preview_sun") {
                std::istringstream ss(cmd.Args);
                float az = 45.0f, el = 35.264f;
                if (ss >> az >> el) m_Editor->SetPreviewSun(az, el);
            } else if (cmd.Op == "set_sun") {
                std::istringstream ss(cmd.Args);
                float az = 45.0f, el = 50.0f;
                if (!(ss >> az >> el))
                    throw std::runtime_error("VisualCapture: set_sun expects <azimuth> <elevation> [tempK] [sourceAngleDeg] [intensity]");
                float tempK = 0.0f, srcDeg = 0.0f, intensity = 1.0f;
                std::optional<float> optTemp, optSrc, optInt;
                if (ss >> tempK) optTemp = tempK;
                if (ss >> srcDeg) optSrc = srcDeg;
                if (ss >> intensity) optInt = intensity;
                if (!m_Editor->ApplySunAngles(az, el, optTemp, optSrc, optInt))
                    throw std::runtime_error("VisualCapture: set_sun found no DirectionalLightComponent in active scene");
            } else if (cmd.Op == "set_sky_atmo") {
                std::istringstream ss(cmd.Args);
                int skyType = 2;
                float mieR = 0.003996f, mieG = 0.003996f, mieB = 0.003996f;
                float aerialDist = 32.0f, aerialStart = 0.0f, aerialInt = 1.0f;
                if (!(ss >> skyType >> mieR >> mieG >> mieB >> aerialDist >> aerialStart >> aerialInt))
                    throw std::runtime_error("VisualCapture: set_sky_atmo expects <type> <mieR> <mieG> <mieB> <apDist> <apStart> <apInt> [cloudCov] [solidLower] [lhR lhG lhB]");
                float cloudCov = 0.0f;
                std::optional<float> optCloud;
                int solidLower = 0;
                glm::vec3 lhCol(0.05f, 0.08f, 0.14f);
                if (ss >> cloudCov) optCloud = cloudCov;
                if (ss >> solidLower >> lhCol.r >> lhCol.g >> lhCol.b) {}
                if (!m_Editor->ApplySkyAtmosphereForCapture(skyType, {mieR, mieG, mieB}, aerialDist, aerialStart, aerialInt, optCloud, solidLower != 0, lhCol))
                    throw std::runtime_error("VisualCapture: set_sky_atmo found no SkyboxComponent in active scene");
            } else if (cmd.Op == "set_moon") {
                std::istringstream ss(cmd.Args);
                float az = 180.0f, el = 25.0f, intensity = 0.7f, srcDeg = 2.2f;
                if (!(ss >> az >> el >> intensity))
                    throw std::runtime_error("VisualCapture: set_moon expects <azimuth> <elevation> <intensity> [sourceAngleDeg]");
                std::optional<float> optSrc;
                if (ss >> srcDeg) optSrc = srcDeg;
                if (!m_Editor->ApplyMoonAnglesForCapture(az, el, intensity, optSrc))
                    throw std::runtime_error("VisualCapture: set_moon failed");
            } else if (cmd.Op == "set_atmo_debug") {
                EditorLayer::RenderFXOverride fx;
                fx.AtmoDebugView = std::stoi(cmd.Args);
                m_Editor->ApplyRenderFXOverride(fx);
            } else if (cmd.Op == "preview_env") {
                if (cmd.Args == "match_scene" || cmd.Args == "scene") {
                    m_Editor->SetPreviewEnvironmentMode(PreviewEnvironmentMode::MatchScene);
                } else {
                    m_Editor->SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                }
            } else if (cmd.Op == "preview_policy") {
                m_Editor->SetPreviewMatchScenePolicy(cmd.Args == "1" || cmd.Args == "true" || cmd.Args == "on");
            } else if (cmd.Op == "assert_scene_state") {
                const auto state = m_Editor->SceneStateForCapture();
                if (!((cmd.Args == "play" && state == EditorLayer::SceneState::Play) ||
                      (cmd.Args == "edit" && state == EditorLayer::SceneState::Edit)))
                    throw std::runtime_error("VisualCapture: unexpected scene state, expected " + cmd.Args);
                KITE_INFO("VISUAL_SCENE_STATE {}", cmd.Args);
            } else if (cmd.Op == "studio_from_flat" || cmd.Op == "instance_from_flat") {
                const auto path = FileSystem::ResolveAssetPath(PathFromUtf8(cmd.Args));
                if (!std::filesystem::is_regular_file(path))
                    throw std::runtime_error("Missing source material " + cmd.Args);
                const bool instance = cmd.Op == "instance_from_flat";
                m_Editor->OpenFlatForCapture(path, instance);
                if (instance && !m_Editor->InstancePanelForCapture().IsResolvedValid())
                    throw std::runtime_error("Failed to convert instance " + cmd.Args);
            } else if (cmd.Op == "instance_roundtrip") {
                auto& panel = m_Editor->InstancePanelForCapture();
                if (!panel.IsLoaded() || panel.IsDirty() || !panel.CurrentPath())
                    throw std::runtime_error("Expected a saved instance");
                const auto path = *panel.CurrentPath();
                const auto original = panel.Document();
                if (!panel.SetScalarOverride("Roughness", {MaterialValueType::Float, {0.23f}}) ||
                    !panel.IsDirty() || !panel.IsResolvedValid())
                    throw std::runtime_error("Instance edit failed");
                const auto edited = panel.Document();
                if (!panel.ResetAllToParent() || panel.Document() == edited || !panel.Undo() ||
                    panel.Document() != edited || !panel.Undo() || panel.Document() != original ||
                    !panel.Redo() || panel.Document() != edited || !panel.Save() || !panel.OpenFile(path) ||
                    panel.IsDirty() || panel.Document() != edited || !panel.IsResolvedValid())
                    throw std::runtime_error("Instance reset, undo or save/reopen failed");
                KITE_INFO("VISUAL_INSTANCE_ROUNDTRIP path={}", PathToUtf8(path));
            } else if (cmd.Op == "instance_layer_stack_roundtrip") {
                auto& panel = m_Editor->InstancePanelForCapture();
                if (!panel.IsLoaded() || !panel.CurrentPath())
                    throw std::runtime_error("Expected a loaded instance for layer stack roundtrip");
                const auto path = *panel.CurrentPath();
                const uint64_t lSoil = panel.AddLayer("builtin://layers/ML_Soil", "", "Soil");
                const uint64_t lGrass = panel.AddLayer("builtin://layers/ML_Grass", "builtin://blends/MLB_HeightLerpRNM", "Grass");
                const uint64_t lWet = panel.AddLayer("builtin://layers/ML_Wetness", "builtin://blends/MLB_WeightBlend", "Wetness");
                if (!lSoil || !lGrass || !lWet || !panel.IsResolvedValid())
                    throw std::runtime_error("Layer stack creation failed");
                if (!panel.SetLayerScalarOverride(lSoil, "Roughness", {MaterialValueType::Float, {0.91f}}) ||
                    !panel.MoveLayer(2u, 1u))
                    throw std::runtime_error("Layer override/reorder failed");
                const uint64_t lSoilDup = panel.DuplicateLayer(lSoil);
                if (!lSoilDup ||
                    !panel.SetLayerScalarOverride(lSoilDup, "Roughness", {MaterialValueType::Float, {0.18f}}) ||
                    !panel.Undo() || !panel.Redo() || !panel.Save() || !panel.OpenFile(path) ||
                    !panel.IsResolvedValid() || panel.Document().LayerStack.size() != 4u)
                    throw std::runtime_error("Layer stack duplicate, undo, save, or reload failed");
                KITE_INFO("VISUAL_INSTANCE_LAYER_STACK_ROUNDTRIP path={} layers={}",
                          PathToUtf8(path), panel.Document().LayerStack.size());
            } else if (cmd.Op == "studio_solo_texture") {
                auto& panel = m_Editor->GetMaterialGraphStudioPanel();
                if (cmd.Args == "off") panel.StopPreviewingNode();
                else {
                    const auto& nodes = panel.Session().Document().Nodes;
                    const auto it = std::find_if(nodes.begin(), nodes.end(),
                        [](const auto& n) { return n.Type == "SampleTexture2D"; });
                    if (it == nodes.end() || !panel.StartPreviewingNode(it->ID, "rgb"))
                        throw std::runtime_error("Could not preview a texture node");
                }
            } else if (cmd.Op == "open_material_graph") {
                if (!m_Editor->OpenMaterialGraphAssetForCapture(cmd.Args))
                    throw std::runtime_error("VisualCapture: material graph not found: " + cmd.Args);
            } else if (cmd.Op == "studio_flush") {
                m_Editor->GetMaterialGraphStudioPanel().FlushAsyncCompile();
            } else if (cmd.Op == "studio_apply") {
                if (!m_Editor->GetMaterialGraphStudioPanel().Apply())
                    throw std::runtime_error("VisualCapture: studio Apply failed");
            } else if (cmd.Op == "studio_save") {
                std::string saveErr;
                if (!m_Editor->GetMaterialGraphStudioPanel().SaveDocument(&saveErr))
                    throw std::runtime_error("VisualCapture: studio Save failed: " + saveErr);
            } else if (cmd.Op == "studio_preview_mesh") {
                auto& panel = m_Editor->GetMaterialGraphStudioPanel();
                if (cmd.Args == "sphere") panel.SetPreviewMeshType(PreviewMeshType::Sphere);
                else if (cmd.Args == "cube") panel.SetPreviewMeshType(PreviewMeshType::Cube);
                else if (cmd.Args == "plane") panel.SetPreviewMeshType(PreviewMeshType::Plane);
                else if (cmd.Args == "cylinder") panel.SetPreviewMeshType(PreviewMeshType::Cylinder);
            } else if (cmd.Op == "studio_preview_env") {
                auto& panel = m_Editor->GetMaterialGraphStudioPanel();
                if (cmd.Args == "match_scene") {
                    panel.SetPreviewUseHDRISkybox(false);
                    panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::MatchScene);
                } else if (cmd.Args == "sky") {
                    panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                    panel.SetPreviewUseHDRISkybox(true);
                } else {
                    panel.SetPreviewUseHDRISkybox(false);
                    panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                }
            } else if (cmd.Op == "studio_preview_collapsed") {
                m_Editor->GetMaterialGraphStudioPanel().SetPreviewCollapsed(cmd.Args == "1" || cmd.Args == "true");
            } else if (cmd.Op == "workspace") {
                if (cmd.Args == "scene") {
                    m_Editor->SetSceneWorkspaceActiveForCapture();
                    m_WaitFrames = 2;
                    return;
                }
            } else if (cmd.Op == "studio_select_node") {
                const uint64_t nodeID = std::stoull(cmd.Args);
                m_Editor->GetMaterialGraphStudioPanel().Session().SetSelection({nodeID});
            } else if (cmd.Op == "studio_move_node") {
                std::istringstream ss(cmd.Args);
                uint64_t nodeID = 0;
                float x = 0.0f, y = 0.0f;
                if (!(ss >> nodeID >> x >> y))
                    throw std::runtime_error("VisualCapture: studio_move_node expects <id> <x> <y>");
                m_Editor->GetMaterialGraphStudioPanel().Session().SetNodePosition(nodeID, {x, y});
            } else if (cmd.Op == "studio_set_node_prop") {
                std::istringstream ss(cmd.Args);
                uint64_t nodeID = 0;
                std::string propName, propValue;
                if (!(ss >> nodeID >> propName >> propValue))
                    throw std::runtime_error("VisualCapture: studio_set_node_prop expects <id> <prop> <val>");
                auto& panel = m_Editor->GetMaterialGraphStudioPanel();
                MaterialGraphDiagnostic diag;
                if (!panel.Session().SetNodeProperty(nodeID, propName, propValue, &diag))
                    throw std::runtime_error("VisualCapture: SetNodeProperty failed: " + diag.Message);
                panel.RequestAsyncCompile(true);
            } else if (cmd.Op == "studio_undo") {
                auto& panel = m_Editor->GetMaterialGraphStudioPanel();
                if (!panel.Session().Undo())
                    throw std::runtime_error("VisualCapture: studio_undo had nothing to undo");
                panel.RequestAsyncCompile(true);
            } else if (cmd.Op == "focus") {
                m_Editor->RequestFocusWindow(cmd.Args);
            } else if (cmd.Op == "scroll_inspector") {
                m_Editor->RequestInspectorScroll(std::stof(cmd.Args));
            } else if (cmd.Op == "telemetry") {
                m_Editor->SetTelemetryVisible(cmd.Args == "1" || cmd.Args == "true");
            } else if (cmd.Op == "vsync") {
                Application::Get().GetWindow().SetVSync(cmd.Args == "1" || cmd.Args == "true" || cmd.Args == "on");
            } else if (cmd.Op == "perf_threads") {
                m_Editor->SetPerfThreadsExpandedForTest(cmd.Args == "1" || cmd.Args == "true" || cmd.Args == "on");
            } else if (cmd.Op == "perf_overlay") {
                m_Editor->SetFpsOverlayVisibleForTest(cmd.Args == "1" || cmd.Args == "true" || cmd.Args == "on");
            } else if (cmd.Op == "resize_scene_split") {
                const float ratio = std::clamp(std::stof(cmd.Args), 0.15f, 0.85f);
                if (ImGuiWindow* sceneWin = ImGui::FindWindowByName("Scene")) {
                    for (ImGuiDockNode* cur = sceneWin->DockNode; cur && cur->ParentNode; cur = cur->ParentNode) {
                        ImGuiDockNode* parent = cur->ParentNode;
                        if (parent->IsSplitNode() && parent->SplitAxis == ImGuiAxis_X &&
                            parent->ChildNodes[0] && parent->ChildNodes[1]) {
                            const float totalW = std::max(100.0f, parent->Size.x);
                            parent->ChildNodes[0]->SizeRef.x = totalW * ratio;
                            parent->ChildNodes[1]->SizeRef.x = totalW * (1.0f - ratio);
                            break;
                        }
                    }
                }
            } else if (cmd.Op == "compile_scripts") {
                m_Editor->TriggerScriptCompilationAndReload();
                if (ScriptCompiler::Get().IsCompiling()) {
                    m_WaitingScriptCompile = true;
                } else {
                    m_WaitFrames = 2;
                }
                return;
            } else if (cmd.Op == "open_canvas_designer") {
                auto p = PathFromUtf8(cmd.Args);
                if (!p.is_absolute()) {
                    const auto relAsset = FileSystem::ResolveAssetPath(p);
                    if (std::filesystem::exists(relAsset)) p = relAsset;
                    else p = m_PlanPath.parent_path() / p;
                }
                m_Editor->OpenUICanvasDesigner(p);
                auto& panel = m_Editor->GetCanvasDesignerPanel();
                panel.SetOpen(true);
                KITE_INFO("VISUAL_CAPTURE_OPEN_DESIGNER path={0} isOpen={1}", PathToUtf8(p), panel.IsOpen());
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "designer_preset") {
                m_Editor->GetCanvasDesignerPanel().SetResolutionPreset(std::stoi(cmd.Args));
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "designer_dpi") {
                m_Editor->GetCanvasDesignerPanel().SetDPIScalePreset(std::stof(cmd.Args));
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "designer_trigger") {
                m_Editor->GetCanvasDesignerPanel().TriggerPreviewActionForTesting(cmd.Args);
                m_WaitFrames = 1;
                return;
            } else if (cmd.Op == "open_animation_studio") {
                if (!m_Editor->OpenAnimationAssetForCapture(PathFromUtf8(cmd.Args)))
                    throw std::runtime_error("VisualCapture: animation asset not found: " + cmd.Args);
                m_WaitFrames = 3;
                return;
            } else if (cmd.Op == "anim_studio_mode") {
                AnimationStudioMode mode = AnimationStudioMode::Rig;
                if (cmd.Args == "rig") mode = AnimationStudioMode::Rig;
                else if (cmd.Args == "clip") mode = AnimationStudioMode::Clip;
                else if (cmd.Args == "controller") mode = AnimationStudioMode::Controller;
                else if (cmd.Args == "retarget") mode = AnimationStudioMode::Retarget;
                else throw std::runtime_error("VisualCapture: unknown anim_studio_mode: " + cmd.Args);
                m_Editor->GetAnimationStudioPanel().SetMode(mode);
                m_WaitFrames = 3;
                return;
            } else if (cmd.Op == "open_vfx_studio") {
                auto p = PathFromUtf8(cmd.Args);
                if (!p.is_absolute()) {
                    const auto relAsset = FileSystem::ResolveAssetPath(p);
                    if (std::filesystem::exists(relAsset)) p = relAsset;
                    else p = m_PlanPath.parent_path() / p;
                }
                if (!m_Editor->OpenVFXAssetForCapture(p))
                    throw std::runtime_error("VisualCapture: VFX asset not found: " + cmd.Args);
                m_WaitFrames = 3;
                return;
            } else if (cmd.Op == "vfx_studio_mode") {
                std::string modeStr = cmd.Args;
                std::transform(modeStr.begin(), modeStr.end(), modeStr.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                VFXStudioMode mode = VFXStudioMode::Stack;
                if (modeStr == "stack") mode = VFXStudioMode::Stack;
                else if (modeStr == "graph") mode = VFXStudioMode::Graph;
                else if (modeStr == "diagnostics") mode = VFXStudioMode::Diagnostics;
                else throw std::runtime_error("VisualCapture: unknown vfx_studio_mode: " + cmd.Args);
                m_Editor->GetVFXStudioPanel().SetMode(mode);
                m_WaitFrames = 3;
                return;
            } else if (cmd.Op == "vfx_seek") {
                const float seekSec = std::stof(cmd.Args);
                m_Editor->GetVFXStudioPanel().SeekTo(seekSec);
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "vfx_apply") {
                if (!m_Editor->GetVFXStudioPanel().ApplyToSelectedEntity())
                    throw std::runtime_error("VisualCapture: vfx_apply failed");
                m_WaitFrames = 2;
                return;
            } else if (cmd.Op == "vfx_save") {
                std::string saveErr;
                if (!m_Editor->GetVFXStudioPanel().SaveDocument(&saveErr))
                    throw std::runtime_error("VisualCapture: vfx_save failed: " + saveErr);
            } else if (cmd.Op == "vfx_flush_compile") {
                (void)m_Editor->GetVFXStudioPanel().FlushPendingCompiles();
                m_WaitFrames = 2;
                return;
            } else {
                throw std::runtime_error("VisualCapture: unknown command: " + cmd.Op);
            }
        }
    }
};

} // namespace

bool WriteEditorPngRGBA8(
    const std::filesystem::path& path,
    uint32_t width,
    uint32_t height,
    const std::vector<uint8_t>& rgba8) {
    return WritePngRGBA8(path, width, height, rgba8);
}

bool CaptureEditorTextureRGBA8(
    RHI::RHITexture* texture,
    uint32_t& outW,
    uint32_t& outH,
    std::vector<uint8_t>& outRgba8,
    std::string& outStats) {
    return CaptureTextureRGBA8(texture, outW, outH, outRgba8, outStats);
}

std::shared_ptr<Layer> CreateEditorVisualCaptureLayer(
    std::shared_ptr<EditorLayer> editor,
    const std::filesystem::path& planPath,
    bool& completed) {
    return std::make_shared<VisualCaptureLayer>(std::move(editor), planPath, completed);
}

} // namespace Kite
