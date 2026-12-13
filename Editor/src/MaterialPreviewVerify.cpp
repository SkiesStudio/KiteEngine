#include "MaterialPreviewVerify.hpp"
#include "VisualCapture.hpp"

#include <Kite/Application.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/Layer.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGeometryCapture.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace Kite {
    namespace {

        constexpr uint32_t kVerifyWidth = 512u;
        constexpr uint32_t kWarmupFrames = 4u;

        class MaterialPreviewVerifyLayer final : public Layer {
        public:
            MaterialPreviewVerifyLayer(std::filesystem::path assetPath,
                                       std::filesystem::path outputPngPath,
                                       std::optional<bool> tessOverride,
                                       MaterialPreviewPreset preset,
                                       bool& completed, const std::string& expectedGeometry, bool measuredGrass, float groundElevation)
                : Layer("MaterialPreviewVerifyLayer"),
                  m_AssetPath(std::move(assetPath)),
                  m_OutputPath(std::move(outputPngPath)),
                  m_TessOverride(tessOverride),
                  m_Preset(preset),
                  m_Completed(completed), m_ExpectedGeometry(expectedGeometry), m_MeasuredGrass(measuredGrass), m_GroundElevation(groundElevation) {}

            void OnUpdate(Timestep) override {
                if (m_Done) return;
                if (!RHI::RHIDevice::Get().IsNativeReady() || !RenderService::Get().IsInitialized()) {
                    return;
                }

                if (!m_Initialized) {
                    std::filesystem::path resolved = m_AssetPath;
                    if (!std::filesystem::exists(resolved)) {
                        const auto vfsCandidate = FileSystem::ResolveAssetPath(m_AssetPath);
                        if (std::filesystem::exists(vfsCandidate)) {
                            resolved = vfsCandidate;
                        }
                    }
                    if (!std::filesystem::exists(resolved)) {
                        throw std::runtime_error("VerifyMaterialPreview: asset not found: " + PathToUtf8(m_AssetPath));
                    }

                    m_Panel.SetPreviewPreset(m_Preset);
                    if (!m_ExpectedGeometry.empty()) m_Panel.EnableDepthVerification();
                    m_Panel.SetAsset(resolved);
                    if (!m_Panel.HasAsset()) {
                        throw std::runtime_error("VerifyMaterialPreview: failed to load preview asset: " + PathToUtf8(resolved));
                    }
                    if (m_TessOverride.has_value()) {
                        m_Panel.SetTessellationEnabled(*m_TessOverride);
                    }
                    if (m_GroundElevation > 0) m_Panel.SetGroundPreview(m_GroundElevation);
                    if (m_MeasuredGrass) {
                        m_Panel.SetPreviewMapping(PreviewMapping{true, glm::vec2(.85f)});
                    }
                    m_Panel.FlushTexturePreload();
                    m_Initialized = true;
                }

                // Configure offscreen targets matching the preview panel's current policy
                const bool wantsTess = m_Panel.IsTessellationEnabled();
                SceneRenderSettings settings = m_Panel.VerificationSettings();

                const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
                    .ResolveSettings(settings);
                const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, nullptr);
                ViewTargetContract::ViewTargetPolicyInput targetInput;
                const auto side = m_MeasuredGrass ? 1024u : kVerifyWidth;
                targetInput.Width = side;
                targetInput.Height = side;
                targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
                targetInput.EnableDepth = true;
                targetInput.OwnPrimary = true;
                const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
                if (!m_Targets || !m_Targets->IsValid() || m_Targets->GetDesc() != targetDesc) {
                    auto candidate = std::make_shared<RHI::RHIViewTargets>();
                    bool ok = false;
                    auto cfgFn = [&] { ok = candidate->Configure(targetDesc); };
                    if (!ImGuiLayer::ExecuteOnActiveOwnerThread(cfgFn)) {
                        cfgFn();
                    }
                    if (!ok) {
                        throw std::runtime_error("VerifyMaterialPreview: failed configuring RHIViewTargets");
                    }
                    m_Targets = std::move(candidate);
                }

                if (!m_Panel.RenderHeadlessPreview(
                        side,
                        side,
                        m_Targets->Get(RHI::RHIViewTarget::Color),
                        m_Targets->Get(RHI::RHIViewTarget::Depth),
                        m_Targets)) {
                    throw std::runtime_error("VerifyMaterialPreview: RenderHeadlessPreview failed: " + m_Panel.GetRenderDiagnostic());
                }

                ++m_FrameCount;
                if (m_MeasuredGrass && m_FrameCount == 12) {
                    const auto& effective = m_Panel.GetLastEffectiveRoute();
                    KITE_INFO("Measured preview frame {} light={} shadows={} geometry={}", m_FrameCount,
                        effective.EffectiveLightingRoute, effective.EffectiveShadowRoute, effective.EffectiveGeometryRoute);
                }
                if (m_FrameCount < (m_MeasuredGrass ? 12u : kWarmupFrames)) {
                    return;
                }

                uint32_t w = 0u, h = 0u;
                std::vector<uint8_t> rgba8;
                std::string stats;
                if (!CaptureEditorTextureRGBA8(m_Targets->Get(RHI::RHIViewTarget::Color), w, h, rgba8, stats)) {
                    throw std::runtime_error("VerifyMaterialPreview: CaptureEditorTextureRGBA8 failed");
                }
                if (!WriteEditorPngRGBA8(m_OutputPath, w, h, rgba8)) {
                    throw std::runtime_error("VerifyMaterialPreview: WriteEditorPngRGBA8 failed: " + PathToUtf8(m_OutputPath));
                }

                const auto telem = m_Panel.GetTelemetrySummary();
                const auto& route = m_Panel.GetLastEffectiveRoute().EffectiveGeometryRoute;
                if (!m_ExpectedGeometry.empty()) {
                    MaterialGeometryCapture capture;
                    bool captured = false;
                    auto read = [&] {
                        auto* depth = m_Targets->Get(RHI::RHIViewTarget::Depth);
                        captured = depth && capture.Read(RenderService::Get(), *depth, wantsTess);
                    };
                    if (!ImGuiLayer::ExecuteOnActiveOwnerThread(read)) read();
                    auto sidecar = m_OutputPath;
                    sidecar.replace_extension(".geometry");
                    if (!captured || !capture.Write(sidecar, m_Panel.GetLastPreviewProjection(), route,
                            m_Panel.GetLastMaterialIndex(), m_Panel.PreviewMapsPresent()) ||
                        !capture.MatchesRoute(route, m_ExpectedGeometry, wantsTess))
                        throw std::runtime_error("VerifyMaterialPreview: geometry or map check failed, actual=" + route);
                }
                KITE_INFO("VerifyMaterialPreview PASS: asset={0} output={1} route={2} ibl={3} relief={4} ({5})",
                          PathToUtf8(m_AssetPath),
                          PathToUtf8(m_OutputPath),
                          route,
                          telem.IBLLabel,
                          telem.ReliefLabel,
                          stats);

                m_Panel.ShutdownPreview();
                m_Targets.reset();
                m_Done = true;
                m_Completed = true;
                Application::Get().Close();
            }

        private:
            std::filesystem::path m_AssetPath;
            std::filesystem::path m_OutputPath;
            std::optional<bool> m_TessOverride;
            MaterialPreviewPreset m_Preset = MaterialPreviewPreset::DarkStudio;
            bool& m_Completed;
            std::string m_ExpectedGeometry;
            bool m_MeasuredGrass = false;
            float m_GroundElevation = 0.f;
            AssetPreviewPanel m_Panel;
            std::shared_ptr<RHI::RHIViewTargets> m_Targets;
            bool m_Initialized = false;
            bool m_Done = false;
            uint32_t m_FrameCount = 0u;
        };

    } // namespace

    std::shared_ptr<Layer> CreateMaterialPreviewVerifyLayer(
        const std::filesystem::path& assetPath,
        const std::filesystem::path& outputPngPath,
        std::optional<bool> tessOverride,
        MaterialPreviewPreset preset,
        bool& completed, const std::string& expectedGeometry, bool measuredGrass, float groundElevation) {
        return std::make_shared<MaterialPreviewVerifyLayer>(
            assetPath, outputPngPath, tessOverride, preset, completed, expectedGeometry, measuredGrass, groundElevation);
    }
} // namespace Kite
