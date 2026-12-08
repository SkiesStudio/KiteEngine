#include "DDGIPass.hpp"
#include "SceneFrameState.hpp"
#include <Kite/GIService.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/ViewContext.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace RHI;

    DDGIPass::ViewDirtyState& DDGIPass::AcquireViewDirtyState(
        uint64_t viewTargetsKey,
        uint64_t stateHash,
        uint32_t totalProbes,
        bool resetSeed) {
        ViewDirtyState* chosen = nullptr;
        for (auto& entry : m_ViewDirtyStates) {
            if (entry.ViewTargetsKey == viewTargetsKey) {
                chosen = &entry;
                break;
            }
            if (!chosen && entry.ViewTargetsKey == 0ull) {
                chosen = &entry;
            }
        }
        if (!chosen) {
            chosen = &m_ViewDirtyStates[0];
        }
        if (chosen->ViewTargetsKey != viewTargetsKey ||
            chosen->StateHash != stateHash ||
            chosen->ProbeCount != totalProbes ||
            resetSeed) {
            chosen->ViewTargetsKey = viewTargetsKey;
            chosen->StateHash = stateHash;
            chosen->ProbeCount = totalProbes;
            chosen->DirtyQueue.clear();
            chosen->DirtyQueue.reserve(totalProbes);
            chosen->DirtyHead = 0;
            chosen->DirtyFlags.assign(totalProbes, 0u);
            chosen->ProbeRelocationCache.assign(totalProbes, glm::vec4(0.0f));
            chosen->ActiveProbeCount = 0;
            chosen->RelocatedProbeCount = 0;
            chosen->InactiveProbeCount = 0;
        } else {
            if (chosen->DirtyFlags.size() != totalProbes) {
                chosen->DirtyFlags.resize(totalProbes, 0u);
            }
            if (chosen->ProbeRelocationCache.size() != totalProbes) {
                chosen->ProbeRelocationCache.resize(totalProbes, glm::vec4(0.0f));
                RecomputeProbeStateCounts(*chosen);
            }
        }
        return *chosen;
    }

    void DDGIPass::RecomputeProbeStateCounts(ViewDirtyState& state) {
        uint32_t active = 0u;
        uint32_t relocated = 0u;
        uint32_t inactive = 0u;
        for (const auto& entry : state.ProbeRelocationCache) {
            if (entry.w < -0.5f) {
                ++inactive;
            } else if (entry.w > 1.5f) {
                ++active;
                ++relocated;
            } else if (entry.w > 0.5f) {
                ++active;
            }
        }
        state.ActiveProbeCount = active;
        state.RelocatedProbeCount = relocated;
        state.InactiveProbeCount = inactive;
    }

    void DDGIPass::PollCompletedRelocationReadbacks() {
        auto& device = RHIDevice::Get();
        for (auto& slot : m_RelocationReadbackRing) {
            if (!slot.Pending || !slot.Buffer.IsValid() || slot.Count == 0u) {
                continue;
            }
            if (!slot.Token || !device.IsCompleted(slot.Token)) {
                continue;
            }
            std::array<glm::vec4, DDGIContract::HardMaxProbesPerFrame> readResults{};
            const uint32_t count = std::min(slot.Count, DDGIContract::HardMaxProbesPerFrame);
            if (void* mapped = slot.Buffer.Map()) {
                std::memcpy(readResults.data(), mapped, static_cast<size_t>(count) * sizeof(glm::vec4));
                slot.Buffer.Unmap();

                for (auto& state : m_ViewDirtyStates) {
                    if (state.ViewTargetsKey == slot.ViewTargetsKey &&
                        state.StateHash == slot.StateHash &&
                        state.ProbeCount == slot.ProbeCount) {
                        for (uint32_t i = 0u; i < count; ++i) {
                            const uint32_t globalIdx = slot.ProbeIndices[i];
                            const uint32_t c = slot.CascadeIndices[i];
                            if (globalIdx >= state.ProbeRelocationCache.size()) {
                                continue;
                            }
                            glm::vec4 val = readResults[i];
                            if (!std::isfinite(val.x) || !std::isfinite(val.y) ||
                                !std::isfinite(val.z) || !std::isfinite(val.w)) {
                                continue;
                            }
                            const glm::vec4 prevVal = state.ProbeRelocationCache[globalIdx];
                            const float movedDist = glm::length(glm::vec3(val) - glm::vec3(prevVal));
                            state.ProbeRelocationCache[globalIdx] = val;
                            if (movedDist > 0.05f &&
                                globalIdx < state.DirtyFlags.size() && state.DirtyFlags[globalIdx] == 0u) {
                                state.DirtyFlags[globalIdx] = 1u;
                                state.DirtyQueue.push_back(DDGIContract::PackUpdateBatchSlot(globalIdx, c, true));
                            }
                        }
                        RecomputeProbeStateCounts(state);
                        break;
                    }
                }
            }
            slot.Pending = false;
            slot.Token = {};
            slot.Count = 0u;
        }
    }

    void DDGIPass::EnqueuePerimeterDirtyProbes(
        ViewDirtyState& state,
        const glm::ivec3& dims,
        uint32_t probesPerCascade,
        uint32_t cascadeCount,
        const DDGIContract::DDGIScrollStep& scrollStep) {
        for (uint32_t c = 0u; c < cascadeCount; ++c) {
            const uint32_t cascadeBase = c * probesPerCascade;
            if (scrollStep.FullReset[c]) {
                for (uint32_t localIdx = 0u; localIdx < probesPerCascade; ++localIdx) {
                    const uint32_t globalIdx = cascadeBase + localIdx;
                    if (globalIdx < state.ProbeRelocationCache.size()) {
                        state.ProbeRelocationCache[globalIdx] = glm::vec4(0.0f);
                    }
                    if (globalIdx < state.DirtyFlags.size() && state.DirtyFlags[globalIdx] == 0u) {
                        state.DirtyFlags[globalIdx] = 1u;
                        state.DirtyQueue.push_back(DDGIContract::PackUpdateBatchSlot(globalIdx, c, true));
                    }
                }
                continue;
            }
            const glm::ivec3 delta = scrollStep.DeltaCell[c];
            if (delta.x == 0 && delta.y == 0 && delta.z == 0) {
                continue;
            }
            for (int y = 0; y < dims.y; ++y) {
                const bool yExposed = (delta.y > 0 && y >= dims.y - delta.y) || (delta.y < 0 && y < -delta.y);
                for (int z = 0; z < dims.z; ++z) {
                    const bool zExposed = (delta.z > 0 && z >= dims.z - delta.z) || (delta.z < 0 && z < -delta.z);
                    for (int x = 0; x < dims.x; ++x) {
                        const bool xExposed = (delta.x > 0 && x >= dims.x - delta.x) || (delta.x < 0 && x < -delta.x);
                        if (!(xExposed || yExposed || zExposed)) {
                            continue;
                        }
                        const glm::ivec3 storageCoord = DDGIContract::ComputeToroidalStorageCoord(
                            {x, y, z}, scrollStep.ScrollOffset[c], dims);
                        const uint32_t localIdx = DDGIContract::ProbeCoordToIndex(storageCoord, dims);
                        const uint32_t globalIdx = cascadeBase + localIdx;
                        if (globalIdx < state.ProbeRelocationCache.size()) {
                            state.ProbeRelocationCache[globalIdx] = glm::vec4(0.0f);
                        }
                        if (globalIdx < state.DirtyFlags.size() && state.DirtyFlags[globalIdx] == 0u) {
                            state.DirtyFlags[globalIdx] = 1u;
                            state.DirtyQueue.push_back(DDGIContract::PackUpdateBatchSlot(globalIdx, c, true));
                        }
                    }
                }
            }
        }
        RecomputeProbeStateCounts(state);
    }

    bool DDGIPass::BuildPlan(
        ViewContext& viewCtx,
        const RenderWorld& world,
        const DDGIHistoryFrame& previous,
        uint64_t stateHash,
        const GIFrame& giFrame,
        const RHI::RHISceneConstants& mainSceneConstants,
        const RHISkyboxConstants* skyboxBaseConstants,
        bool hasSkyboxDraw,
        RHIViewTargets* viewTargets,
        std::vector<DDGICaptureDraw>&& draws,
        DDGIPlan& outPlan) {
        outPlan.Active = false;
        outPlan.ResetSeed = false;
        outPlan.NeedsClearPass = false;
        outPlan.HasHistory = false;
        outPlan.HasSkyboxDraw = false;
        outPlan.StateHash = 0;
        outPlan.ProbeCount = 0;
        outPlan.ProbesPerCascade = 0;
        outPlan.CascadeCount = 1;
        outPlan.StartProbeCursor = 0;
        outPlan.UpdateCount = 0;
        outPlan.NextProbeCursor = 0;
        outPlan.NextCascadeCursor = 0;
        outPlan.PendingDirtyCount = 0;
        outPlan.ActiveProbeCount = 0;
        outPlan.RelocatedProbeCount = 0;
        outPlan.InactiveProbeCount = 0;
        outPlan.ReadbackSlotIndex = UINT32_MAX;
        outPlan.AtlasBytes = 0;
        outPlan.RequestedBackend = DDGIBackendMode::RasterCapture;
        outPlan.EffectiveBackend = DDGIBackendMode::RasterCapture;
        outPlan.CaptureConstantsCB = nullptr;
        outPlan.Draws.clear();
        outPlan.Faces.clear();
        outPlan.Constants = {};

        PollCompletedRelocationReadbacks();

        if (!giFrame.UpdateScheduled || !world.DDGIProbeGrid || !viewTargets) {
            UpdateMemoryTelemetry(0ull);
            return true;
        }
        auto* irrad = viewTargets->GetDDGI();
        auto* dist = viewTargets->GetDDGIDistance();
        if (!irrad || !irrad->IsValid() || !irrad->GetUAV() || !irrad->GetSRV() ||
            !dist || !dist->IsValid() || !dist->GetUAV() || !dist->GetSRV()) {
            return false;
        }
        if (!EnsureScratchTargets()) {
            return false;
        }

        const auto& grid = *world.DDGIProbeGrid;
        const uint32_t cascadeCount = std::clamp(giFrame.CascadeCount, 1u, DDGIContract::MaxCascades);
        const auto extent = DDGIContract::ComputeAtlasExtent(grid.GridDimensions, cascadeCount);
        if (!extent.Valid || extent.ProbeCount == 0 || extent.ProbesPerCascade == 0 ||
            irrad->GetWidth() != extent.IrradianceWidth || irrad->GetHeight() != extent.IrradianceHeight ||
            dist->GetWidth() != extent.DistanceWidth || dist->GetHeight() != extent.DistanceHeight) {
            return false;
        }

        const bool hasHistory = previous.Valid && previous.CascadeCount == cascadeCount &&
            previous.ProbesPerCascade == extent.ProbesPerCascade;
        const bool resetSeed = !hasHistory;
        const glm::vec3 cameraPos = viewCtx.GetInput().Camera.GetPosition();
        const DDGIContract::DDGIScrollStep scrollStep = DDGIContract::EvaluateCascadeScrollStep(
            grid, cascadeCount, cameraPos, hasHistory ? previous : DDGIHistoryFrame{});
        const bool needsClearPass = resetSeed || scrollStep.AnyInvalidation;

        const uint32_t updateCount = DDGIContract::ComputeStaggeredUpdateCount(
            extent.ProbeCount, giFrame.UpdateFraction, giFrame.MaxProbesPerFrame, resetSeed);
        if (updateCount == 0u || updateCount > DDGIContract::HardMaxProbesPerFrame) {
            return false;
        }

        const uint64_t viewKey = reinterpret_cast<uintptr_t>(viewTargets) ^ viewTargets->GetGeneration();
        auto& dirtyState = AcquireViewDirtyState(viewKey, stateHash, extent.ProbeCount, resetSeed);
        if (!resetSeed && scrollStep.AnyInvalidation) {
            EnqueuePerimeterDirtyProbes(
                dirtyState, grid.GridDimensions, extent.ProbesPerCascade, cascadeCount, scrollStep);
        }

        // Build batch update list: prioritize dirty toroidal perimeter probes, then interleaved cascade round-robin.
        std::array<uint32_t, DDGIContract::HardMaxProbesPerFrame> batchPacked{};
        std::array<uint32_t, DDGIContract::MaxCascades> cascadeCursors = hasHistory
            ? std::array<uint32_t, DDGIContract::MaxCascades>{
                previous.Cascades[0].RoundRobinCursor % extent.ProbesPerCascade,
                previous.Cascades[1].RoundRobinCursor % extent.ProbesPerCascade,
                previous.Cascades[2].RoundRobinCursor % extent.ProbesPerCascade }
            : std::array<uint32_t, DDGIContract::MaxCascades>{ 0u, 0u, 0u };
        uint32_t cascadeCursor = hasHistory ? (previous.NextCascadeCursor % cascadeCount) : 0u;
        uint32_t selectedCount = 0u;

        while (selectedCount < updateCount && dirtyState.DirtyHead < dirtyState.DirtyQueue.size()) {
            const uint32_t packed = dirtyState.DirtyQueue[dirtyState.DirtyHead++];
            const uint32_t globalIdx = packed & 0xFFFFu;
            if (globalIdx < dirtyState.DirtyFlags.size() && dirtyState.DirtyFlags[globalIdx] != 0u) {
                dirtyState.DirtyFlags[globalIdx] = 0u;
                batchPacked[selectedCount++] = packed;
            }
        }
        if (dirtyState.DirtyHead >= dirtyState.DirtyQueue.size()) {
            dirtyState.DirtyHead = 0;
            dirtyState.DirtyQueue.clear();
        }
        const uint32_t remainingDirtyCount = static_cast<uint32_t>(dirtyState.DirtyQueue.size() - dirtyState.DirtyHead);

        while (selectedCount < updateCount) {
            const uint32_t c = cascadeCursor;
            cascadeCursor = (cascadeCursor + 1u) % cascadeCount;
            const uint32_t localIdx = cascadeCursors[c] % extent.ProbesPerCascade;
            cascadeCursors[c] = (localIdx + 1u) % extent.ProbesPerCascade;
            const uint32_t globalIdx = c * extent.ProbesPerCascade + localIdx;

            bool duplicate = false;
            for (uint32_t existing = 0u; existing < selectedCount; ++existing) {
                if ((batchPacked[existing] & 0xFFFFu) == globalIdx) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) {
                batchPacked[selectedCount++] = DDGIContract::PackUpdateBatchSlot(
                    globalIdx, c, resetSeed || scrollStep.FullReset[c]);
            } else if (extent.ProbeCount <= selectedCount) {
                break;
            }
        }

        uint32_t capCols = 0, capRows = 0, capW = 0, capH = 0;
        DDGIContract::ComputeCaptureScratchLayout(selectedCount, capCols, capRows, capW, capH);

        float maxRayDist0 = 0.0f;
        float outerMaxRayDist = 0.0f;
        std::array<glm::vec3, DDGIContract::MaxCascades> cascadeOrigins{};
        std::array<glm::vec3, DDGIContract::MaxCascades> cascadeSpacings{};
        std::array<float, DDGIContract::MaxCascades> cascadeMaxDists{};
        uint32_t resetMaskBits = 0u;
        for (uint32_t c = 0u; c < cascadeCount; ++c) {
            cascadeSpacings[c] = DDGIContract::ComputeCascadeSpacing(grid, c);
            cascadeOrigins[c] = DDGIContract::ComputeCascadeWorldOrigin(grid, c, cameraPos);
            cascadeMaxDists[c] = DDGIContract::ComputeProbeMaxDistance(cascadeSpacings[c]);
            outerMaxRayDist = std::max(outerMaxRayDist, cascadeMaxDists[c]);
            if (scrollStep.FullReset[c]) {
                resetMaskBits |= (1u << c);
            }
        }
        maxRayDist0 = cascadeMaxDists[0];
        const float captureNear = 0.05f;
        const float captureFar = std::max(outerMaxRayDist * 2.0f, 120.0f);

        outPlan.Active = true;
        outPlan.ResetSeed = resetSeed;
        outPlan.NeedsClearPass = needsClearPass;
        outPlan.HasHistory = hasHistory;
        outPlan.HasSkyboxDraw = hasSkyboxDraw && skyboxBaseConstants != nullptr;
        outPlan.StateHash = stateHash;
        outPlan.ProbeCount = extent.ProbeCount;
        outPlan.ProbesPerCascade = extent.ProbesPerCascade;
        outPlan.CascadeCount = cascadeCount;
        outPlan.StartProbeCursor = batchPacked[0] & 0xFFFFu;
        outPlan.UpdateCount = selectedCount;
        outPlan.NextProbeCursor = (cascadeCursors[0] % extent.ProbesPerCascade);
        outPlan.NextCascadeCursor = cascadeCursor;
        outPlan.PendingDirtyCount = remainingDirtyCount;
        outPlan.ActiveProbeCount = dirtyState.ActiveProbeCount;
        outPlan.RelocatedProbeCount = dirtyState.RelocatedProbeCount;
        outPlan.InactiveProbeCount = dirtyState.InactiveProbeCount;
        outPlan.RequestedBackend = giFrame.RequestedBackend;
        outPlan.EffectiveBackend = giFrame.EffectiveBackend;
        outPlan.RaysPerProbe = giFrame.RaysPerProbe;
        outPlan.ScrollStep = scrollStep;
        outPlan.NextCascadeCursors = cascadeCursors;
        outPlan.CaptureCols = capCols;
        outPlan.CaptureRows = capRows;
        outPlan.CaptureWidth = capW;
        outPlan.CaptureHeight = capH;
        outPlan.CaptureNear = captureNear;
        outPlan.CaptureFar = captureFar;
        outPlan.ProbeMaxDistance = outerMaxRayDist;
        outPlan.AtlasExtent = extent;
        outPlan.Draws = std::move(draws);

        auto& cb = outPlan.Constants;
        cb.ScreenSize = glm::vec4(
            static_cast<float>(viewCtx.GetInput().Width),
            static_cast<float>(viewCtx.GetInput().Height),
            1.0f / static_cast<float>(std::max(1u, viewCtx.GetInput().Width)),
            1.0f / static_cast<float>(std::max(1u, viewCtx.GetInput().Height)));
        cb.AtlasSize = glm::vec4(
            static_cast<float>(extent.IrradianceWidth),
            static_cast<float>(extent.IrradianceHeight),
            static_cast<float>(extent.DistanceWidth),
            static_cast<float>(extent.DistanceHeight));
        cb.GridDimensions = glm::vec4(
            static_cast<float>(grid.GridDimensions.x),
            static_cast<float>(grid.GridDimensions.y),
            static_cast<float>(grid.GridDimensions.z),
            static_cast<float>(extent.ProbesPerCascade));
        cb.GridOrigin = glm::vec4(cascadeOrigins[0], static_cast<float>(extent.AtlasCols));
        cb.GridSpacing = glm::vec4(cascadeSpacings[0], maxRayDist0);
        cb.Params = glm::vec4(
            giFrame.EnergyMultiplier,
            giFrame.Hysteresis,
            giFrame.ViewBias,
            giFrame.NormalBias);
        cb.UpdateParams = glm::vec4(
            static_cast<float>(outPlan.StartProbeCursor),
            static_cast<float>(selectedCount),
            static_cast<float>(capCols),
            (outPlan.EffectiveBackend == DDGIBackendMode::RTDDGI)
                ? static_cast<float>(outPlan.RaysPerProbe)
                : static_cast<float>(DDGIContract::CaptureFaceResolution));
        cb.Flags = glm::vec4(
            1.0f, // Forward diffuse GI sampling enabled after DDGIUpdate completes
            hasHistory ? 1.0f : 0.0f,
            resetSeed ? 1.0f : 0.0f,
            static_cast<float>(extent.AtlasRows));
        const uint32_t featureBits =
            (giFrame.EnableProbeRelocation ? 1u : 0u) |
            (giFrame.EnableProbeClassification ? 2u : 0u);
        cb.ClipParams = glm::vec4(
            captureNear,
            captureFar,
            static_cast<float>(cascadeCount),
            static_cast<float>(featureBits));
        for (uint32_t c = 0u; c < DDGIContract::MaxCascades; ++c) {
            if (c < cascadeCount) {
                cb.CascadeOrigin[c] = glm::vec4(cascadeOrigins[c], cascadeMaxDists[c]);
                cb.CascadeSpacing[c] = glm::vec4(cascadeSpacings[c], giFrame.CascadeBlendFraction);
                cb.CascadeScrollOffset[c] = glm::vec4(
                    static_cast<float>(scrollStep.ScrollOffset[c].x),
                    static_cast<float>(scrollStep.ScrollOffset[c].y),
                    static_cast<float>(scrollStep.ScrollOffset[c].z),
                    1.0f);
                cb.CascadeScrollDelta[c] = glm::vec4(
                    static_cast<float>(scrollStep.DeltaCell[c].x),
                    static_cast<float>(scrollStep.DeltaCell[c].y),
                    static_cast<float>(scrollStep.DeltaCell[c].z),
                    scrollStep.FullReset[c] ? 1.0f : 0.0f);
            } else {
                cb.CascadeOrigin[c] = {};
                cb.CascadeSpacing[c] = {};
                cb.CascadeScrollOffset[c] = { 0.0f, 0.0f, 0.0f, 0.0f };
                cb.CascadeScrollDelta[c] = {};
            }
        }
        cb.RelocationParams = glm::vec4(
            giFrame.RelocationMinFrontfaceDist,
            giFrame.RelocationMaxOffsetFraction,
            static_cast<float>(resetMaskBits),
            static_cast<float>(extent.ProbeCount));
        for (uint32_t slot = 0u; slot < selectedCount; ++slot) {
            cb.UpdateBatchPacked[slot >> 2u][slot & 3u] = batchPacked[slot];
        }

        const uint64_t irradBytes = static_cast<uint64_t>(extent.IrradianceWidth) * extent.IrradianceHeight * 8ull;
        const uint64_t distBytes = static_cast<uint64_t>(extent.DistanceWidth) * extent.DistanceHeight * 8ull;
        const uint64_t scratchBytes =
            static_cast<uint64_t>(m_CaptureColor.GetWidth()) * m_CaptureColor.GetHeight() * 8ull +
            static_cast<uint64_t>(m_CaptureDepth.GetWidth()) * m_CaptureDepth.GetHeight() * 4ull +
            m_RelocationFeedbackGPU.GetDesc().Size;
        outPlan.AtlasBytes = irradBytes + distBytes + scratchBytes;
        UpdateMemoryTelemetry(outPlan.AtlasBytes);

        // Claim an idle non-stalling HostReadback slot for this frame's relocation metadata DMA.
        auto& device = RHIDevice::Get();
        for (uint32_t i = 0u; i < static_cast<uint32_t>(m_RelocationReadbackRing.size()); ++i) {
            auto& rb = m_RelocationReadbackRing[i];
            if (rb.Buffer.IsValid() && (!rb.Pending || (rb.Token && device.IsCompleted(rb.Token)))) {
                rb.Pending = true;
                rb.Token = {};
                rb.ViewTargetsKey = viewKey;
                rb.StateHash = stateHash;
                rb.ProbeCount = extent.ProbeCount;
                rb.Count = selectedCount;
                for (uint32_t s = 0u; s < selectedCount; ++s) {
                    const uint32_t p = batchPacked[s];
                    rb.ProbeIndices[s] = p & 0xFFFFu;
                    rb.CascadeIndices[s] = static_cast<uint8_t>((p >> 16u) & 0x3u);
                }
                outPlan.ReadbackSlotIndex = i;
                break;
            }
        }

        // Multi-bounce capture samples prior-frame DDGI irradiance only when steady-state history exists.
        auto* captureConstsCB = viewCtx.PreparePassUniform("DDGICaptureConsts", sizeof(DDGIContract::DDGIShaderConstants));
        if (!captureConstsCB) {
            return false;
        }
        DDGIContract::DDGIShaderConstants captureConstants = cb;
        captureConstants.Flags.x = hasHistory ? 1.0f : 0.0f;
        // Apply the authored energy gain at the receiver without amplifying the feedback loop.
        captureConstants.Params.x = 1.0f;
        const auto& shadowView = mainSceneConstants.View;
        captureConstants.CaptureShadowDepth = -glm::vec4(
            shadowView[0][2], shadowView[1][2], shadowView[2][2], shadowView[3][2]);
        if (!captureConstsCB->UpdateData(&captureConstants, sizeof(captureConstants))) {
            return false;
        }
        outPlan.CaptureConstantsCB = captureConstsCB;

        if (outPlan.EffectiveBackend == DDGIBackendMode::RTDDGI) {
            return true;
        }

        const uint32_t totalFaces = selectedCount * DDGIContract::FacesPerProbe;
        outPlan.Faces.reserve(totalFaces);
        for (uint32_t slot = 0u; slot < selectedCount; ++slot) {
            const uint32_t packed = batchPacked[slot];
            const uint32_t globalIdx = packed & 0xFFFFu;
            const uint32_t c = std::min((packed >> 16u) & 0x3u, cascadeCount - 1u);
            const uint32_t localStorageIdx = globalIdx % extent.ProbesPerCascade;
            const glm::ivec3 storageCoord = DDGIContract::ProbeIndexToCoord(localStorageIdx, grid.GridDimensions);
            const glm::ivec3 localCoord = DDGIContract::PositiveMod3(
                storageCoord - scrollStep.ScrollOffset[c], grid.GridDimensions);
            glm::vec3 probePos = cascadeOrigins[c] + glm::vec3(localCoord) * cascadeSpacings[c];
            if (giFrame.EnableProbeRelocation && globalIdx < dirtyState.ProbeRelocationCache.size()) {
                probePos += glm::vec3(dirtyState.ProbeRelocationCache[globalIdx]);
            }

            for (uint32_t face = 0u; face < DDGIContract::FacesPerProbe; ++face) {
                const uint32_t linearIdx = slot * DDGIContract::FacesPerProbe + face;
                const glm::ivec2 tile = DDGIContract::CaptureSlotToTile(slot, face, capCols);
                const PerspectiveCamera faceCam = ReflectionCaptureContract::BuildCubeFaceCamera(
                    probePos, face, captureNear, captureFar);

                auto* sceneCB = viewCtx.PreparePassUniform(
                    m_CaptureSceneNames[linearIdx], sizeof(RHISceneConstants));
                if (!sceneCB) {
                    return false;
                }
                RHISceneConstants faceScene = mainSceneConstants;
                faceScene.View = faceCam.GetViewMatrix();
                faceScene.Projection = faceCam.GetProjectionMatrixZO();
                faceScene.ViewProjection = faceCam.GetViewProjectionMatrixZO();
                faceScene.CameraPosition = glm::vec4(probePos, 1.0f); // Always linear HDR capture
                if (!sceneCB->UpdateData(&faceScene, sizeof(RHISceneConstants))) {
                    return false;
                }

                RHIBuffer* skyCB = nullptr;
                if (outPlan.HasSkyboxDraw) {
                    skyCB = viewCtx.PreparePassUniform(
                        m_CaptureSkyNames[linearIdx], sizeof(RHISkyboxConstants));
                    if (!skyCB) {
                        return false;
                    }
                    RHISkyboxConstants faceSky = *skyboxBaseConstants;
                    faceSky.InvViewProjection = glm::inverse(
                        faceCam.GetUnclippedProjectionMatrixZO() * faceCam.GetViewMatrix());
                    faceSky.CameraPosition = glm::vec4(probePos, 1.0f);
                    faceSky.Params.z = -1.0f; // Force linear HDR radiance into capture atlas
                    faceSky.Params.w = 1.0f;
                    if (faceSky.Reserved[0].x > 0.5f) {
                        faceSky.Reserved[0].z = skyboxBaseConstants->Reserved[0].z;
                    }
                    if (!skyCB->UpdateData(&faceSky, sizeof(RHISkyboxConstants))) {
                        return false;
                    }
                }

                DDGICaptureFaceTarget target{};
                target.ProbeSlot = slot;
                target.FaceIndex = face;
                target.TileX = static_cast<uint32_t>(tile.x);
                target.TileY = static_cast<uint32_t>(tile.y);
                target.ProbeWorldPos = probePos;
                target.CaptureMaxDist = cascadeMaxDists[c];
                target.SceneCB = sceneCB;
                target.SkyCB = skyCB;
                outPlan.Faces.push_back(target);
            }
        }
        return true;
    }

}
