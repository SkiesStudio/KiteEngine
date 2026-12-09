#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <numeric>
#include <unordered_map>
#include <utility>

namespace Kite {

    namespace {
        struct TransparentSVHash {
            using is_transparent = void;
            size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
            size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
        };

        struct TransparentSVEq {
            using is_transparent = void;
            bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
        };

        bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
            if (needle.empty() || haystack.size() < needle.size()) {
                return false;
            }
            const auto it = std::search(
                haystack.begin(), haystack.end(),
                needle.begin(), needle.end(),
                [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) ==
                           std::tolower(static_cast<unsigned char>(b));
                });
            return it != haystack.end();
        }

        const char* ClassifyRenderPassGroupUncached(std::string_view passName) {
            if (ContainsInsensitive(passName, "Water") || ContainsInsensitive(passName, "Underwater")) {
                return "Water";
            }
            if (ContainsInsensitive(passName, "Shadow") || ContainsInsensitive(passName, "VSM") ||
                ContainsInsensitive(passName, "RTShadow")) return "Shadow";
            if (ContainsInsensitive(passName, "NaniteVisualize") ||
                ContainsInsensitive(passName, "Debug") || ContainsInsensitive(passName, "Physics")) {
                return "Debug";
            }
            if (ContainsInsensitive(passName, "ComputeSkinning")) return "Geometry";
            if (ContainsInsensitive(passName, "VisDeferred")) return "Lighting";
            if (ContainsInsensitive(passName, "VisMaterial")) return "Geometry";
            if (ContainsInsensitive(passName, "Visibility") || ContainsInsensitive(passName, "VisBuffer") ||
                ContainsInsensitive(passName, "VisBin") || ContainsInsensitive(passName, "VisHiZ") ||
                ContainsInsensitive(passName, "HiZ") || ContainsInsensitive(passName, "Cluster") ||
                ContainsInsensitive(passName, "Cull") || ContainsInsensitive(passName, "Instance")) {
                return "Visibility";
            }
            if (ContainsInsensitive(passName, "Decal")) return "Decal";
            if (ContainsInsensitive(passName, "DDGI") || ContainsInsensitive(passName, "Froxel") ||
                ContainsInsensitive(passName, "Fog") || ContainsInsensitive(passName, "GI")) {
                return "GI";
            }
            if (ContainsInsensitive(passName, "SSR") || ContainsInsensitive(passName, "Reflection") ||
                ContainsInsensitive(passName, "RTRefl") ||
                ContainsInsensitive(passName, "Planar") || ContainsInsensitive(passName, "IBL")) {
                return "Reflection";
            }
            if (ContainsInsensitive(passName, "RTDebug")) {
                return "Debug";
            }
            if (ContainsInsensitive(passName, "RayTrace") || ContainsInsensitive(passName, "RayTracing") ||
                ContainsInsensitive(passName, "TLAS") || ContainsInsensitive(passName, "BLAS") ||
                ContainsInsensitive(passName, "SVGF")) {
                return "RayTracing";
            }
            if (ContainsInsensitive(passName, "Light") || ContainsInsensitive(passName, "GTAO") ||
                ContainsInsensitive(passName, "SSAO")) {
                return "Lighting";
            }
            if (ContainsInsensitive(passName, "Transparent") || ContainsInsensitive(passName, "Refraction") ||
                ContainsInsensitive(passName, "Subsurface")) {
                return "Transparent";
            }
            if (ContainsInsensitive(passName, "VFX") || ContainsInsensitive(passName, "Particle")) {
                return "VFX";
            }
            if (ContainsInsensitive(passName, "Forward") || ContainsInsensitive(passName, "Geometry") ||
                ContainsInsensitive(passName, "Depth") || ContainsInsensitive(passName, "Opaque") ||
                ContainsInsensitive(passName, "Receiver") || ContainsInsensitive(passName, "GBuffer")) {
                return "Geometry";
            }
            if (ContainsInsensitive(passName, "Post") || ContainsInsensitive(passName, "Tone") ||
                ContainsInsensitive(passName, "Bloom") || ContainsInsensitive(passName, "FXAA") ||
                ContainsInsensitive(passName, "TAA") || ContainsInsensitive(passName, "Skybox") ||
                ContainsInsensitive(passName, "Resolve") || ContainsInsensitive(passName, "Reactive") ||
                ContainsInsensitive(passName, "Export")) {
                return "PostProcess";
            }
            return "Other";
        }

        thread_local std::vector<std::string> s_RecycledPassNames;

        void RecyclePassName(std::string& s) {
            if (s.capacity() > 15u && s_RecycledPassNames.size() < 128u) {
                s_RecycledPassNames.push_back(std::move(s));
            }
            s.clear();
        }

        std::string AcquirePassName(std::string_view name) {
            if (!s_RecycledPassNames.empty()) {
                std::string s = std::move(s_RecycledPassNames.back());
                s_RecycledPassNames.pop_back();
                s.assign(name);
                return s;
            }
            return std::string(name);
        }

        PercentileStats ComputePercentiles(const std::vector<double>& samples) {
            PercentileStats stats{};
            if (samples.empty()) {
                return stats;
            }
            std::vector<double> sorted = samples;
            std::sort(sorted.begin(), sorted.end());
            const size_t n = sorted.size();
            auto atPct = [&](double pct) -> double {
                const size_t raw = static_cast<size_t>(std::ceil(pct * static_cast<double>(n)));
                const size_t idx = (raw > 0) ? std::min(n - 1, raw - 1) : 0;
                return sorted[idx];
            };
            const double sum = std::accumulate(sorted.begin(), sorted.end(), 0.0);
            stats.P50 = atPct(0.50);
            stats.P95 = atPct(0.95);
            stats.P99 = atPct(0.99);
            stats.Max = sorted.back();
            stats.Avg = sum / static_cast<double>(n);
            stats.SampleCount = static_cast<uint32_t>(n);
            return stats;
        }
    } // namespace

    std::string ClassifyRenderPassGroup(std::string_view passName) {
        thread_local std::unordered_map<std::string, const char*, TransparentSVHash, TransparentSVEq> cache;
        if (const auto it = cache.find(passName); it != cache.end()) {
            return std::string(it->second);
        }
        const char* group = ClassifyRenderPassGroupUncached(passName);
        if (cache.size() < 512u) {
            cache.emplace(std::string(passName), group);
        }
        return std::string(group);
    }

    void RenderDiagnostics::BeginFrame(uint64_t frameIndex, uint64_t targetGeneration) {
        const auto previousGPUValidity = m_Frame.GPUValidity;
        const double previousGPUTime = m_Frame.GPUTimeMilliseconds;
        const uint64_t previousResolvedGPUFrame = m_Frame.ResolvedGPUFrameIndex;
        const PercentileStats previousCPUPct = m_Frame.CPUPercentiles;
        const PercentileStats previousGPUPct = m_Frame.GPUPercentiles;
        auto savedPasses = std::move(m_Frame.Passes);
        for (auto& p : savedPasses) {
            RecyclePassName(p.Name);
        }
        savedPasses.clear();
        if (savedPasses.capacity() < 64u) savedPasses.reserve(64u);
        m_Frame = {};
        m_Frame.Passes = std::move(savedPasses);
        m_Frame.FrameIndex = frameIndex;
        m_Frame.ResolvedGPUFrameIndex = previousResolvedGPUFrame;
        m_Frame.TargetGeneration = targetGeneration;
        // Timestamp readback completes one submission later. Carry the
        // previous submission's result into the new frame instead of losing
        // it when the frame-local pass list is reset.
        m_Frame.GPUValidity = previousGPUValidity;
        m_Frame.GPUTimeMilliseconds = previousGPUTime;
        m_Frame.CPUPercentiles = previousCPUPct;
        m_Frame.GPUPercentiles = previousGPUPct;
        m_ActivePass = static_cast<size_t>(-1);
    }

    RenderPassDiagnostic& RenderDiagnostics::BeginPass(const std::string& name, std::string group) {
        auto& pass = m_Frame.Passes.emplace_back();
        m_ActivePass = m_Frame.Passes.size() - 1;
        pass.Name = AcquirePassName(name);
        pass.Group = group.empty() ? ClassifyRenderPassGroup(name) : std::move(group);
        pass.Status = DiagnosticStatus::NotRun;
        return pass;
    }

    void RenderDiagnostics::EndPass(DiagnosticStatus status, double cpuMilliseconds, double gpuMilliseconds,
                                    DiagnosticValidity gpuValidity, uint32_t drawCalls, uint32_t dispatches,
                                    std::string reason, uint32_t indirectDrawCalls,
                                    uint64_t trianglesSubmitted, uint64_t primitivesSubmitted,
                                    uint64_t trianglesRendered) {
        if (m_ActivePass == static_cast<size_t>(-1) || m_ActivePass >= m_Frame.Passes.size()) return;
        auto& pass = m_Frame.Passes[m_ActivePass];
        pass.Status = status;
        pass.CPUTimeMilliseconds = cpuMilliseconds;
        pass.GPUTimeMilliseconds = gpuMilliseconds;
        pass.GPUValidity = gpuValidity;
        pass.DrawCalls = drawCalls;
        pass.IndirectDrawCalls = indirectDrawCalls;
        pass.Dispatches = dispatches;
        pass.TrianglesSubmitted = trianglesSubmitted;
        pass.TrianglesRendered = trianglesRendered;
        pass.PrimitivesSubmitted = primitivesSubmitted;
        pass.Reason = std::move(reason);
        m_ActivePass = static_cast<size_t>(-1);
    }

    void RenderDiagnostics::SetFrameGPUTime(double milliseconds, DiagnosticValidity validity, uint64_t resolvedGPUFrameIndex) {
        m_Frame.GPUTimeMilliseconds = validity == DiagnosticValidity::Valid ? milliseconds : 0.0;
        m_Frame.GPUValidity = validity;
        if (resolvedGPUFrameIndex != 0) {
            m_Frame.ResolvedGPUFrameIndex = resolvedGPUFrameIndex;
        }
    }

    bool RenderDiagnostics::ApplyResolvedPassGPUTime(std::string_view passName, double gpuMilliseconds, DiagnosticValidity validity) {
        for (auto& pass : m_Frame.Passes) {
            if (pass.Name == passName && pass.GPUValidity == DiagnosticValidity::Unknown) {
                pass.GPUTimeMilliseconds = (validity == DiagnosticValidity::Valid) ? gpuMilliseconds : 0.0;
                pass.GPUValidity = validity;
                return true;
            }
        }
        return false;
    }

    void RenderDiagnostics::AddFallback(std::string reason) { m_Frame.Fallbacks.push_back(std::move(reason)); }
    void RenderDiagnostics::AddError(std::string reason) { m_Frame.Errors.push_back(std::move(reason)); }
    void RenderDiagnostics::SetCounters(uint32_t drawCalls,
                                        uint32_t dispatches,
                                        uint32_t indirectDrawCalls,
                                        uint64_t trianglesSubmitted,
                                        uint64_t primitivesSubmitted,
                                        uint64_t trianglesRendered) {
        m_Frame.DrawCalls = drawCalls;
        m_Frame.Dispatches = dispatches;
        m_Frame.IndirectDrawCalls = indirectDrawCalls;
        m_Frame.TotalTrianglesSubmitted = trianglesSubmitted;
        m_Frame.TotalPrimitivesSubmitted = primitivesSubmitted;
        m_Frame.TotalTrianglesRendered = trianglesRendered;
    }

    void RenderDiagnostics::SetMemoryTelemetry(uint64_t vramCommitted,
                                               uint64_t vramBudget,
                                               bool vramValid,
                                               uint64_t transientUnaliased,
                                               uint64_t transientAliased) {
        m_Frame.VRAMCommittedBytes = vramCommitted;
        m_Frame.VRAMBudgetBytes = vramBudget;
        m_Frame.VRAMQueryValid = vramValid;
        m_Frame.TransientUnaliasedBytes = transientUnaliased;
        m_Frame.TransientAliasedBytes = transientAliased;
        m_Frame.TransientAliasingRatio = (transientAliased > 0ull)
            ? static_cast<float>(static_cast<double>(transientUnaliased) / static_cast<double>(transientAliased))
            : 1.0f;
    }

    void RenderDiagnostics::RecordFrameTimingHistory(double cpuMilliseconds, double gpuMilliseconds, DiagnosticValidity gpuValidity) {
        m_Frame.TotalCPUTimeMilliseconds = cpuMilliseconds;
        m_CPUHistory.push_back(cpuMilliseconds);
        if (m_CPUHistory.size() > PercentileHistoryCapacity) {
            m_CPUHistory.erase(m_CPUHistory.begin(),
                               m_CPUHistory.begin() + static_cast<ptrdiff_t>(m_CPUHistory.size() - PercentileHistoryCapacity));
        }
        if (gpuValidity == DiagnosticValidity::Valid && gpuMilliseconds >= 0.0) {
            m_GPUHistory.push_back(gpuMilliseconds);
            if (m_GPUHistory.size() > PercentileHistoryCapacity) {
                m_GPUHistory.erase(m_GPUHistory.begin(),
                                   m_GPUHistory.begin() + static_cast<ptrdiff_t>(m_GPUHistory.size() - PercentileHistoryCapacity));
            }
        }
        m_Frame.CPUPercentiles = ComputePercentiles(m_CPUHistory);
        m_Frame.GPUPercentiles = ComputePercentiles(m_GPUHistory);
    }

    void RenderDiagnostics::ResetHistory() {
        m_CPUHistory.clear();
        m_GPUHistory.clear();
        m_Frame.CPUPercentiles = {};
        m_Frame.GPUPercentiles = {};
    }
    void RenderDiagnostics::AddMaterial(uint32_t entityID, const ResolvedSurface& surface) {
        m_Frame.Materials.push_back({entityID, surface.Generation, surface.ShaderGeneration,
            surface.Evaluation, surface.UnsupportedFeatures, surface.Valid, surface.Fallback, surface.Diagnostic});
    }

    RenderSkinningRoutingSummary RenderWorld::SummarizeSkinningRouting() const {
        RenderSkinningRoutingSummary summary;
        for (const auto& skin : Skins) {
            if (!skin.Visible) continue;
            if (skin.NativeView && !skin.NativeView->IsValid()) continue;
            if (skin.CurrPalette.empty() && skin.BoneMatrices.empty() && !skin.NativeView) continue;
            ++summary.TotalVisibleSkins;
            if (skin.RoutePolicy == SkinningRoutePolicy::ComputePreDeformedVB) {
                ++summary.ComputePreDeformedCount;
            } else {
                ++summary.VertexShaderSkinnedCount;
            }
        }
        summary.DeferredRTOmittedCount = summary.VertexShaderSkinnedCount;
        if (summary.DeferredRTOmittedCount > 0u) {
            summary.OmissionReason =
                "M16_RT_DEFERRED_VS_SKINNING_OMITTED: M16 hardware ray tracing is deferred; "
                "VertexShader-skinned deforming instances are omitted from RT acceleration structures "
                "and shaded via raster/SSR/IBL (ComputePreDeformedVB seam reserved).";
        }
        return summary;
    }
}
