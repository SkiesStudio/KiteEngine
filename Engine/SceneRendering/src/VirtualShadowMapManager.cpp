#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>

#include <algorithm>
#include <cstring>

namespace Kite {

    namespace {

        bool HasAnyRequestedBitInView(const VSMViewDesc& view,
                                      std::span<const uint32_t> requestBits) noexcept {
            if ((view.TableLayoutAndFlags.w & kVSMViewFlagActive) == 0u) {
                return false;
            }
            const uint32_t base = view.TableLayoutAndFlags.x;
            const uint32_t dim = view.TableLayoutAndFlags.y;
            if (dim == 0u || base >= requestBits.size()) {
                return false;
            }
            const size_t end = std::min<size_t>(
                static_cast<size_t>(base) + static_cast<size_t>(dim) * static_cast<size_t>(dim),
                requestBits.size());
            for (size_t idx = base; idx < end; ++idx) {
                if ((requestBits[idx] & kVSMPageFlagRequested) != 0u) {
                    return true;
                }
            }
            return false;
        }

    } // namespace

    VirtualShadowMapManager::~VirtualShadowMapManager() {
        Shutdown();
    }

    void VirtualShadowMapManager::ReleaseTelemetryAllocation() {
        if (m_RegisteredPoolBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VSMPhysicalPagePool, m_RegisteredPoolBytes);
            m_RegisteredPoolBytes = 0ull;
        }
    }

    bool VirtualShadowMapManager::AllocatePoolResources(RHI::RHIDevice& device, uint32_t budgetMB) {
        const auto cfg = ComputeVSMPhysicalPoolConfig(budgetMB, device.GetCapabilities().MaxTextureDimension2D);
        if (m_Initialized && m_PoolConfig.PoolDim == cfg.PoolDim && m_PhysicalPagePool.IsValid()) {
            return true;
        }
        if (m_Initialized) {
            device.WaitIdle();
        }

        ReleaseTelemetryAllocation();
        m_PhysicalPagePool.Shutdown();
        m_PhysicalPoolLastLayout = RHI::RHIResourceLayout::Undefined;

        auto poolDesc = RHI::RHITextureDesc::StorageTexture2D(
            cfg.PoolDim, cfg.PoolDim, RHI::RHITextureFormat::R32_UINT, "VSMPhysicalPagePool");
        poolDesc.Usage = RHI::RHITextureUsage::ShaderResource |
                         RHI::RHITextureUsage::Storage |
                         RHI::RHITextureUsage::CopySource |
                         RHI::RHITextureUsage::CopyDest |
                         RHI::RHITextureUsage::HostTransfer;
        if (!m_PhysicalPagePool.Init(poolDesc)) {
            KITE_CORE_ERROR("VirtualShadowMapManager: failed to allocate {}x{} R32_UINT physical pool.",
                            cfg.PoolDim, cfg.PoolDim);
            return false;
        }

        m_PoolConfig = cfg;
        m_RegisteredPoolBytes = cfg.PoolBytes;
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VSMPhysicalPagePool, m_RegisteredPoolBytes);
        m_PhysicalTiles.assign(m_PoolConfig.MaxPhysicalPages, VSMPhysicalTileMeta{});
        std::fill(m_PageTable.begin(), m_PageTable.end(), 0u);
        std::fill(m_LastGPURequestBits.begin(), m_LastGPURequestBits.end(), 0u);
        std::fill(m_MergedRequestBits.begin(), m_MergedRequestBits.end(), 0u);
        m_DirtyPhysicalTiles.clear();
        m_PageCache.Reset();
        for (auto& prev : m_PrevClipmaps) {
            prev = {};
        }
        m_PrevLocalViewLayout.clear();
        m_LocalNonHeroMipBias = 0u;
        m_LocalGlobalMipBias = 0u;
        m_DirectionalMipBias = 0u;
        m_CalmPoolFrames = 0u;
        m_SevereOverflowStreak = 0u;
        m_FallbackCooldownFrames = 0u;
        m_ExhaustionM23FallbackRecommended = false;
        m_LastReadbackSequence = m_SubmitSequence;
        m_LastBiasChangeSubmitSequence = 0ull;
        m_LastOverflowCountedSequence = 0ull;
        m_AllocationSequence = 0ull;
        m_HasGPURequestSnapshot = false;
        for (auto& slot : m_Slots) {
            slot.Completion = {};
            slot.HasSubmittedReadback = false;
            slot.InFlight = false;
        }
        m_PageTableUploadPending = true;
        m_PageTableUploadedOnGPU = false;
        m_DirtyTileListUploadedOnGPU = false;
        m_PhysicalPoolInitializedOnGPU = false;
        m_DirtyPyramidInitializedOnGPU = false;
        return true;
    }

    bool VirtualShadowMapManager::Init(RHI::RHIDevice& device, uint32_t physicalPoolBudgetMB) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return AllocatePoolResources(device, physicalPoolBudgetMB);
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();
        m_PageTable.assign(kVSMPageTableMaxEntries, 0u);
        m_LastGPURequestBits.assign(kVSMPageTableMaxEntries, 0u);
        m_MergedRequestBits.assign(kVSMPageTableMaxEntries, 0u);

        if (!AllocatePoolResources(device, physicalPoolBudgetMB)) {
            Shutdown();
            return false;
        }

        if (!m_VirtualPageTableBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMPageTableMaxEntries, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMVirtualPageTable")) ||
            !m_PageRequestBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMPageTableMaxEntries, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMPageRequests")) ||
            !m_MarkStatsBuffer.Init(RHI::RHIBufferDesc::Structured(
                4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMMarkStats")) ||
            !m_DirtyTileListBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxSupportedPhysicalPages, sizeof(uint32_t), false, RHI::RHIMemoryLocation::Device, "VSMDirtyTileList")) ||
            !m_DirtyPyramidBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxTotalViews * kVSMDirtyPyramidEntriesPerView, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMDirtyPyramid"))) {
            KITE_CORE_ERROR("VirtualShadowMapManager: failed to allocate GPU page-table/request buffers.");
            Shutdown();
            return false;
        }

        for (size_t i = 0; i < FrameSlotCount; ++i) {
            auto& slot = m_Slots[i];
            RHI::RHIBufferDesc reqRb{};
            reqRb.Size = static_cast<uint64_t>(kVSMPageTableMaxEntries) * sizeof(uint32_t);
            reqRb.Usage = RHI::RHIBufferUsage::None;
            reqRb.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            reqRb.DebugName = "VSMPageRequestReadback_" + std::to_string(i);

            RHI::RHIBufferDesc statsRb{};
            statsRb.Size = 4ull * sizeof(uint32_t);
            statsRb.Usage = RHI::RHIBufferUsage::None;
            statsRb.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            statsRb.DebugName = "VSMMarkStatsReadback_" + std::to_string(i);

            if (!slot.ViewDescUploadBuffer.Init(RHI::RHIBufferDesc::Structured(
                    kVSMMaxTotalViews, sizeof(VSMViewDesc), false, RHI::RHIMemoryLocation::HostUpload, "VSMViewsUpload_" + std::to_string(i))) ||
                !slot.ReceiverConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VSMReceiverConstants), RHI::RHIMemoryLocation::HostUpload, "VSMReceiverCB_" + std::to_string(i))) ||
                !slot.MarkConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VSMMarkPagesConstants), RHI::RHIMemoryLocation::HostUpload, "VSMMarkCB_" + std::to_string(i))) ||
                !slot.PageTableUploadBuffer.Init(RHI::RHIBufferDesc::Structured(
                    kVSMPageTableMaxEntries, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, "VSMPageTableUpload_" + std::to_string(i))) ||
                !slot.DirtyTileListUploadBuffer.Init(RHI::RHIBufferDesc::Structured(
                    kVSMMaxSupportedPhysicalPages, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, "VSMDirtyTilesUpload_" + std::to_string(i))) ||
                !slot.PageRequestReadbackBuffer.Init(reqRb) ||
                !slot.MarkStatsReadbackBuffer.Init(statsRb)) {
                KITE_CORE_ERROR("VirtualShadowMapManager: failed to allocate frame slot {} buffers.", i);
                Shutdown();
                return false;
            }
            slot.Completion = {};
            slot.FrameIndex = 0ull;
            slot.SubmitSequence = 0ull;
            slot.HasSubmittedReadback = false;
            slot.InFlight = false;
        }

        m_ActiveSlot = 0u;
        m_Telemetry = {};
        m_Telemetry.PhysicalPoolBudgetMB = physicalPoolBudgetMB;
        m_Telemetry.PhysicalPagesCapacity = m_PoolConfig.MaxPhysicalPages;
        m_Initialized = true;
        return true;
    }

    void VirtualShadowMapManager::Shutdown() {
        ReleaseTelemetryAllocation();
        for (auto& slot : m_Slots) {
            slot.ViewDescUploadBuffer.Shutdown();
            slot.ReceiverConstantsBuffer.Shutdown();
            slot.MarkConstantsBuffer.Shutdown();
            slot.PageTableUploadBuffer.Shutdown();
            slot.DirtyTileListUploadBuffer.Shutdown();
            slot.PageRequestReadbackBuffer.Shutdown();
            slot.MarkStatsReadbackBuffer.Shutdown();
            slot.Completion = {};
            slot.FrameIndex = 0ull;
            slot.SubmitSequence = 0ull;
            slot.HasSubmittedReadback = false;
            slot.InFlight = false;
        }
        m_DirtyPyramidBuffer.Shutdown();
        m_DirtyTileListBuffer.Shutdown();
        m_MarkStatsBuffer.Shutdown();
        m_PageRequestBuffer.Shutdown();
        m_VirtualPageTableBuffer.Shutdown();
        m_PhysicalPagePool.Shutdown();
        m_PageCache.Reset();
        m_PrevTerrainVSMStates.clear();
        m_LastInvalidation = {};
        m_Views.clear();
        m_ViewPriorities.clear();
        m_PageTable.clear();
        m_LastGPURequestBits.clear();
        m_MergedRequestBits.clear();
        m_DirtyPhysicalTiles.clear();
        m_PhysicalTiles.clear();
        for (auto& prev : m_PrevClipmaps) prev = {};
        m_PrevDirectionalCount = 0u;
        m_PrevLocalViewLayout.clear();
        m_LocalNonHeroMipBias = 0u;
        m_LocalGlobalMipBias = 0u;
        m_DirectionalMipBias = 0u;
        m_CalmPoolFrames = 0u;
        m_SevereOverflowStreak = 0u;
        m_FallbackCooldownFrames = 0u;
        m_ExhaustionM23FallbackRecommended = false;
        m_Telemetry = {};
        m_PoolConfig = {};
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_ActiveSlot = 0u;
        m_LastViewportWidth = 0u;
        m_LastViewportHeight = 0u;
        m_LastSubmittedFrameIndex = 0ull;
        m_SubmitSequence = 0ull;
        m_LastReadbackSequence = 0ull;
        m_LastBiasChangeSubmitSequence = 0ull;
        m_LastOverflowCountedSequence = 0ull;
        m_AllocationSequence = 0ull;
        m_HasSubmittedAnyFrame = false;
        m_HasGPURequestSnapshot = false;
        m_PageTableUploadPending = true;
        m_PageTableUploadedOnGPU = false;
        m_DirtyTileListUploadedOnGPU = false;
        m_PhysicalPoolInitializedOnGPU = false;
        m_DirtyPyramidInitializedOnGPU = false;
        m_PhysicalPoolLastLayout = RHI::RHIResourceLayout::Undefined;
        m_Initialized = false;
    }

    void VirtualShadowMapManager::NotifyVPAGPageUpgraded(const glm::vec3& worldMin, const glm::vec3& worldMax) {
        m_PageCache.QueueVPAGUpgradeInvalidation(worldMin, worldMax);
    }

    void VirtualShadowMapManager::SetDeformedCasterBounds(uint64_t casterKey,
                                                        const glm::vec3& worldMin,
                                                        const glm::vec3& worldMax) {
        m_PageCache.SetDeformedCasterBounds(casterKey, worldMin, worldMax);
    }

    void VirtualShadowMapManager::ClearDeformedCasterBounds() {
        m_PageCache.ClearDeformedCasterBounds();
    }

    uint32_t VirtualShadowMapManager::MarkDirtyPagesRasterized() {
        const uint32_t count = VSMPageCache::MarkDirtyPagesRasterized(m_Views, m_PageTable);
        if (count > 0u) {
            m_PageTableUploadPending = true;
        }
        return count;
    }

    void VirtualShadowMapManager::PollCompletedReadbacks() {
        if (!m_Initialized || !m_Device) return;
        FrameSlot* newestCompleted = nullptr;
        for (auto& slot : m_Slots) {
            if (!slot.HasSubmittedReadback) continue;
            if (slot.Completion && !m_Device->IsCompleted(slot.Completion)) continue;
            if (!newestCompleted || slot.SubmitSequence > newestCompleted->SubmitSequence) {
                newestCompleted = &slot;
            }
        }
        if (newestCompleted && newestCompleted->SubmitSequence > m_LastReadbackSequence) {
            uint32_t markWords[4]{};
            if (void* mappedStats = newestCompleted->MarkStatsReadbackBuffer.Map()) {
                std::memcpy(markWords, mappedStats, sizeof(markWords));
                newestCompleted->MarkStatsReadbackBuffer.Unmap();
                m_Telemetry.MarkedDirectionalPagesGPU = markWords[0];
                m_Telemetry.MarkedLocalPagesGPU = markWords[1];
            }

            if (void* mappedReqs = newestCompleted->PageRequestReadbackBuffer.Map()) {
                const auto* reqPtr = static_cast<const uint32_t*>(mappedReqs);
                if (m_LastGPURequestBits.size() != m_PageTable.size()) {
                    m_LastGPURequestBits.assign(m_PageTable.size(), 0u);
                }
                std::memcpy(m_LastGPURequestBits.data(), reqPtr, m_PageTable.size() * sizeof(uint32_t));
                newestCompleted->PageRequestReadbackBuffer.Unmap();
                m_HasGPURequestSnapshot = true;
                m_LastReadbackSequence = newestCompleted->SubmitSequence;
            }
        }
        for (auto& slot : m_Slots) {
            if (!slot.HasSubmittedReadback) continue;
            if (slot.Completion && !m_Device->IsCompleted(slot.Completion)) continue;
            slot.HasSubmittedReadback = false;
            slot.InFlight = false;
        }
    }

    bool VirtualShadowMapManager::BeginFrame(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           const SceneRenderSettings& settings,
                                           uint32_t viewportWidth,
                                           uint32_t viewportHeight,
                                           uint64_t frameIndex) {
        if (!m_Initialized || !m_Device) return false;
        if (m_DeviceEpoch != m_Device->GetEpoch()) {
            if (!Init(*m_Device, settings.VSMPhysicalPoolBudgetMB)) {
                return false;
            }
        }
        AllocatePoolResources(*m_Device, settings.VSMPhysicalPoolBudgetMB);

        m_CurrentFrameIndex = frameIndex;
        PollCompletedReadbacks();

        const bool viewportChanged =
            (m_LastViewportWidth != 0u && m_LastViewportHeight != 0u) &&
            (viewportWidth != m_LastViewportWidth || viewportHeight != m_LastViewportHeight);
        if (m_ExhaustionM23FallbackRecommended && !viewportChanged) {
            if (m_FallbackCooldownFrames > 0u) {
                --m_FallbackCooldownFrames;
                m_LastViewportWidth = viewportWidth;
                m_LastViewportHeight = viewportHeight;
                m_Telemetry.ExhaustionFallbackActive = true;
                return true;
            }
            m_ExhaustionM23FallbackRecommended = false;
            m_SevereOverflowStreak = 0u;
            m_LastBiasChangeSubmitSequence = 0ull;
            m_LastOverflowCountedSequence = 0ull;
            m_HasSubmittedAnyFrame = false;
        }
        const bool resumedAfterInactive =
            m_HasSubmittedAnyFrame && (frameIndex > (m_LastSubmittedFrameIndex + 2ull));
        if (viewportChanged || resumedAfterInactive) {
            m_HasGPURequestSnapshot = false;
            m_LastReadbackSequence = m_SubmitSequence;
            m_LastBiasChangeSubmitSequence = 0ull;
            m_LastOverflowCountedSequence = 0ull;
            std::fill(m_LastGPURequestBits.begin(), m_LastGPURequestBits.end(), 0u);
            std::fill(m_PageTable.begin(), m_PageTable.end(), 0u);
            std::fill(m_PhysicalTiles.begin(), m_PhysicalTiles.end(), VSMPhysicalTileMeta{});
            m_PrevLocalViewLayout.clear();
            m_LocalNonHeroMipBias = 0u;
            m_LocalGlobalMipBias = 0u;
            m_DirectionalMipBias = 0u;
            m_CalmPoolFrames = 0u;
            m_SevereOverflowStreak = 0u;
            m_FallbackCooldownFrames = 0u;
            m_ExhaustionM23FallbackRecommended = false;
            m_HasSubmittedAnyFrame = false;
            m_PageTableUploadPending = true;
        }
        m_LastViewportWidth = viewportWidth;
        m_LastViewportHeight = viewportHeight;

        // Pick a free frame slot
        size_t chosen = FrameSlotCount;
        for (size_t i = 0; i < FrameSlotCount; ++i) {
            auto& s = m_Slots[i];
            if (!s.InFlight || !s.Completion || m_Device->IsCompleted(s.Completion)) {
                if (s.HasSubmittedReadback) {
                    PollCompletedReadbacks();
                }
                s.InFlight = false;
                chosen = i;
                break;
            }
        }
        if (chosen == FrameSlotCount) {
            m_Device->WaitIdle();
            PollCompletedReadbacks();
            for (auto& s : m_Slots) s.InFlight = false;
            chosen = 0u;
        }
        m_ActiveSlot = chosen;

        const RenderDirectionalLight defaultDirLight{};
        const bool hasDirShadowLight = world.DirectionalLight.has_value() && world.DirectionalLight->CastsShadows;
        const RenderDirectionalLight& dirLight = world.DirectionalLight ? *world.DirectionalLight : defaultDirLight;
        const uint32_t clipmapCount = hasDirShadowLight
            ? std::clamp(settings.VSMDirectionalClipmapCount, 1u, kVSMMaxDirectionalClipmaps)
            : 0u;
        const float extent0 = std::clamp(settings.VSMClipmap0WorldExtent, 4.0f, 128.0f);
        const float depthRange = std::max(dirLight.MaxShadowDistance * 2.0f, 128.0f);

        m_Views.clear();
        m_ViewPriorities.clear();
        m_Views.reserve(kVSMMaxTotalViews);

        const bool extentOrCountChanged = (clipmapCount != m_PrevDirectionalCount) ||
                                          (std::abs(extent0 - m_PrevClipmap0Extent) > 1e-4f);
        if (extentOrCountChanged) {
            for (auto& prev : m_PrevClipmaps) prev = {};
        }

        bool anyFullClipmapInvalidation = extentOrCountChanged;
        uint32_t toroidalStripsInvalidated = 0u;
        struct ExposedClipmapStrip {
            uint32_t ViewIndex = 0u;
            glm::ivec2 DeltaPages{ 0, 0 };
        };
        std::array<ExposedClipmapStrip, kVSMMaxDirectionalClipmaps> exposedStrips{};
        uint32_t exposedStripCount = 0u;
        const glm::dvec3 viewOriginD = world.HasViewOrigin ? world.ViewOriginD : glm::dvec3(0.0);
        const glm::dvec3 camPosD = camera.HasAppliedViewOrigin()
            ? camera.GetWorldPositionD()
            : (viewOriginD + glm::dvec3(camera.GetPosition()));
        for (uint32_t c = 0u; c < clipmapCount; ++c) {
            VSMClipmapPrevState prevState = m_PrevClipmaps[c];
            if (extentOrCountChanged) prevState.Valid = false;
            const auto clip = ComputeToroidalClipmapLevel(
                camPosD,
                dirLight.Direction,
                c,
                extent0,
                depthRange,
                prevState,
                viewOriginD);
            if (clip.FullInvalidation) {
                anyFullClipmapInvalidation = true;
            } else if (clip.DeltaPages.x != 0 || clip.DeltaPages.y != 0) {
                toroidalStripsInvalidated += InvalidateToroidalExposedStrips(
                    clip.ViewDesc.TableLayoutAndFlags.x,
                    kVSMDirectionalPageTableDim,
                    prevState.ToroidalOffset,
                    clip.DeltaPages,
                    m_PageTable,
                    m_PhysicalTiles);
                if (exposedStripCount < kVSMMaxDirectionalClipmaps) {
                    exposedStrips[exposedStripCount++] = { c, clip.DeltaPages };
                }
            }
            m_Views.push_back(clip.ViewDesc);
            m_ViewPriorities.push_back(c == 0u ? VSMPagePriorityTier::DirectionalNear : VSMPagePriorityTier::DirectionalMidFar);

            m_PrevClipmaps[c].OriginPages = clip.OriginPages;
            m_PrevClipmaps[c].ToroidalOffset = clip.NewToroidalOffset;
            m_PrevClipmaps[c].OriginDepthPage = clip.OriginDepthPage;
            m_PrevClipmaps[c].LightDirection = glm::vec3(clip.ViewDesc.LightPositionOrDir);
            m_PrevClipmaps[c].Valid = true;
        }
        m_PrevDirectionalCount = clipmapCount;
        m_PrevClipmap0Extent = extent0;

        if (clipmapCount > 0u) {
            auto& coarseView = m_Views[clipmapCount - 1u];
            coarseView.TableLayoutAndFlags.w =
                (coarseView.TableLayoutAndFlags.w & ~kVSMViewPriorityMask) |
                kVSMViewFlagPinnedFallback |
                ((static_cast<uint32_t>(VSMPagePriorityTier::PinnedCoarseFallback) & 0x7u) << kVSMViewPriorityShift);
            m_ViewPriorities[clipmapCount - 1u] = VSMPagePriorityTier::PinnedCoarseFallback;
        }

        const VSMFilterMode clampedFilter =
            (static_cast<uint32_t>(settings.VSMFilter) <= static_cast<uint32_t>(VSMFilterMode::SMRT))
                ? settings.VSMFilter
                : VSMFilterMode::SoftPCF;
        const float transitionFraction = std::clamp(settings.VSMClipmapTransitionFraction, 0.0f, 0.25f);

        m_ReceiverConstants = {};
        m_ReceiverConstants.Config = glm::uvec4(
            1u,
            clipmapCount,
            0u,
            0u);
        m_ReceiverConstants.PoolParams = glm::uvec4(
            m_PoolConfig.PoolDim,
            m_PoolConfig.PageSizeTexels,
            m_PoolConfig.TilesPerAxis,
            m_PoolConfig.MaxPhysicalPages);
        m_ReceiverConstants.BiasParams = glm::vec4(
            dirLight.ShadowBias,
            dirLight.ShadowSlopeBias,
            dirLight.ShadowNormalBias,
            dirLight.ShadowFilterRadius);
        m_ReceiverConstants.ClipmapRangeParams = glm::vec4(
            extent0,
            2.0f,
            dirLight.MaxShadowDistance,
            clipmapCount > 0u ? static_cast<float>(clipmapCount - 1u) : 0.0f);
        m_ReceiverConstants.ViewportParams = glm::vec4(
            static_cast<float>(std::max(viewportWidth, 1u)),
            static_cast<float>(std::max(viewportHeight, 1u)),
            1.0f / static_cast<float>(std::max(viewportWidth, 1u)),
            1.0f / static_cast<float>(std::max(viewportHeight, 1u)));
        m_ReceiverConstants.SoftShadowParams = glm::vec4(
            dirLight.SolarAngularRadius,
            static_cast<float>(std::max(dirLight.ShadowQuality, 1)),
            0.0f,
            static_cast<float>(static_cast<uint32_t>(clampedFilter)));
        m_ReceiverConstants.Reserved[0].x = transitionFraction;
        VSMResetRectLightViewIndices(m_ReceiverConstants);

        VSMLocalBudgetPolicy localPolicy{};
        localPolicy.MaxPhysicalPages = m_PoolConfig.MaxPhysicalPages;
        localPolicy.MaxLocalVirtualDim = std::clamp(settings.VSMLocalLightMaxResolution, 512u, kVSMLocalMaxVirtualDim);
        localPolicy.GlobalMipBias = m_LocalGlobalMipBias;
        localPolicy.NonHeroMipBias = m_LocalNonHeroMipBias;
        localPolicy.MaxActiveLocalViews = kVSMMaxLocalViews;

        BuildLocalShadowViews(
            world,
            camera,
            viewportWidth,
            viewportHeight,
            clipmapCount,
            m_Views,
            m_ReceiverConstants,
            m_ViewPriorities,
            localPolicy);

        const uint32_t totalViews = static_cast<uint32_t>(m_Views.size());
        const uint32_t localViews = totalViews >= clipmapCount ? (totalViews - clipmapCount) : 0u;
        m_ReceiverConstants.Config.z = localViews;
        m_ReceiverConstants.Config.w = totalViews;

        // Track local view table offset/dim changes (e.g. hysteresis step-down or added/removed lights)
        // and cleanly recycle local physical tile bindings without discarding directional clipmaps.
        std::vector<glm::uvec2> currLocalLayout;
        currLocalLayout.reserve(localViews);
        for (uint32_t vi = clipmapCount; vi < totalViews; ++vi) {
            currLocalLayout.emplace_back(m_Views[vi].TableLayoutAndFlags.x, m_Views[vi].TableLayoutAndFlags.y);
        }
        const bool localLayoutChanged = (currLocalLayout != m_PrevLocalViewLayout);
        const uint32_t dirEntriesEnd = clipmapCount * kVSMDirectionalPageTableDim * kVSMDirectionalPageTableDim;
        uint32_t freedLocalEntries = 0u;
        if (localLayoutChanged) {
            freedLocalEntries = FreeVSMPageTableRange(
                dirEntriesEnd, static_cast<uint32_t>(m_PageTable.size()), m_PageTable, m_PhysicalTiles);
            m_PrevLocalViewLayout = std::move(currLocalLayout);
        }

        // 1. Diff Edit+Play shadow caster bounds, VPAG upgrades, & M49 terrain clipmap / deform dirty rects
        for (const auto& tc : world.TerrainClipmaps) {
            if ((tc.Flags & RenderTerrainClipmapFlagVisible) == 0u ||
                (tc.Flags & RenderTerrainClipmapFlagCastsShadows) == 0u) {
                continue;
            }
            auto it = m_PrevTerrainVSMStates.find(tc.ClipmapId);
            const bool originChanged = (it == m_PrevTerrainVSMStates.end()) ||
                (glm::length(it->second.OriginD - tc.AbsOriginD) > 0.5);
            const bool revChanged = (it == m_PrevTerrainVSMStates.end()) ||
                (it->second.ContentRevision != tc.ContentRevision);
            if (originChanged || revChanged) {
                const glm::vec3 wMin = tc.Position + tc.BoundsMin;
                const glm::vec3 wMax = tc.Position + tc.BoundsMax;
                m_PageCache.QueueVPAGUpgradeInvalidation(wMin, wMax);
                m_PrevTerrainVSMStates[tc.ClipmapId] = { tc.ContentRevision, tc.AbsOriginD };
            }
        }
        for (const auto& td : world.TerrainDeformStamps) {
            const float pad = std::max(1.0f, td.RadiusMeters + 1.0f);
            const float dyDown = std::abs(td.DepthDeltaMeters) + 2.0f;
            const float dyUp = std::abs(td.RimHeightMeters) + 2.0f;
            const glm::vec3 sMin(td.Position.x - pad, td.Position.y - dyDown, td.Position.z - pad);
            const glm::vec3 sMax(td.Position.x + pad, td.Position.y + dyUp, td.Position.z + pad);
            m_PageCache.QueueVPAGUpgradeInvalidation(sMin, sMax);
        }
        m_LastInvalidation = m_PageCache.DiffAndInvalidate(world, m_Views, m_PageTable);

        // 2. Merge latest GPU SceneDepth requests with Frame-0 / full-invalidation / local-relayout bootstrap requests
        if (m_MergedRequestBits.size() != m_PageTable.size()) {
            m_MergedRequestBits.assign(m_PageTable.size(), 0u);
        }
        bool anyExistingMapped = false;
        for (const uint32_t entry : m_PageTable) {
            if (VSMIsPageMapped(entry)) {
                anyExistingMapped = true;
                break;
            }
        }
        if (m_HasGPURequestSnapshot && !anyFullClipmapInvalidation && m_LastGPURequestBits.size() == m_PageTable.size()) {
            std::memcpy(m_MergedRequestBits.data(), m_LastGPURequestBits.data(), m_MergedRequestBits.size() * sizeof(uint32_t));
            if (localLayoutChanged && dirEntriesEnd < m_MergedRequestBits.size()) {
                std::fill(m_MergedRequestBits.begin() + dirEntriesEnd, m_MergedRequestBits.end(), 0u);
                if (localViews > 0u && m_LocalGlobalMipBias == 0u && m_LocalNonHeroMipBias == 0u) {
                    VSMPageCache::BuildBootstrapPageRequests(
                        world,
                        std::span<const VSMViewDesc>(m_Views).subspan(clipmapCount),
                        m_PageTable,
                        m_MergedRequestBits);
                }
            }
        } else {
            std::fill(m_MergedRequestBits.begin(), m_MergedRequestBits.end(), 0u);
        }
        const glm::mat4& camView = camera.GetViewMatrix();
        glm::vec3 camFwd(-camView[0][2], -camView[1][2], -camView[2][2]);
        const float camFwdLenSq = glm::dot(camFwd, camFwd);
        camFwd = (std::isfinite(camFwdLenSq) && camFwdLenSq > 1e-12f)
            ? (camFwd * (1.0f / std::sqrt(camFwdLenSq)))
            : glm::vec3(0.0f, 0.0f, -1.0f);

        const bool usedFullBootstrap = !m_HasGPURequestSnapshot || anyFullClipmapInvalidation || !anyExistingMapped;
        if (usedFullBootstrap) {
            VSMBootstrapCameraFilter bootFilter{};
            bootFilter.CameraPosition = camera.GetPosition();
            bootFilter.CameraForward = camFwd;
            bootFilter.FovYDegrees = camera.GetFOV();
            bootFilter.NearClip = camera.GetNearClip();
            bootFilter.OrthoSize = camera.GetOrthographicSize();
            bootFilter.ViewportHeight = std::max(viewportHeight, 1u);
            bootFilter.IsOrthographic = camera.IsOrthographic();
            bootFilter.Enabled = true;
            VSMPageCache::BuildBootstrapPageRequests(world, m_Views, m_PageTable, m_MergedRequestBits, &bootFilter);
        }
        const glm::mat4 invVP = glm::inverse(camera.GetViewProjectionMatrixZO());
        if (exposedStripCount > 0u) {
            for (uint32_t si = 0u; si < exposedStripCount; ++si) {
                const auto& strip = exposedStrips[si];
                if (strip.ViewIndex < m_Views.size()) {
                    const auto& view = m_Views[strip.ViewIndex];
                    const bool clipmapActiveOnGPU =
                        m_LastGPURequestBits.size() == m_PageTable.size() &&
                        HasAnyRequestedBitInView(view, m_LastGPURequestBits);
                    if (m_LastGPURequestBits.size() == m_PageTable.size()) {
                        VSMPageCache::ClearExposedStripRequestBits(view, strip.DeltaPages, m_LastGPURequestBits);
                    }
                    VSMPageCache::ClearExposedStripRequestBits(view, strip.DeltaPages, m_MergedRequestBits);
                    if (!usedFullBootstrap && clipmapActiveOnGPU) {
                        VSMPageCache::BuildExposedStripPageRequests(
                            world, view, strip.DeltaPages, invVP, camera.GetPosition(),
                            camera.GetNearClip(), camera.GetFarClip(), m_MergedRequestBits);
                    }
                }
            }
        }
        const bool usedAnyBootstrap = usedFullBootstrap || localLayoutChanged;

        // 3. Priority-tiered LRU physical allocation & dirty tile collection
        std::array<glm::ivec2, kVSMMaxTotalViews> viewFocusPages{};
        viewFocusPages.fill(glm::ivec2(-1, -1));
        for (uint32_t c = 0u; c < clipmapCount && c < m_Views.size() && c < viewFocusPages.size(); ++c) {
            const float focusDist = std::min(
                std::max(camera.GetFarClip() * 0.25f, 4.0f),
                std::max(m_Views[c].LightPositionOrDir.w * 0.25f, 2.0f));
            const glm::vec3 focusWorld = camera.GetPosition() + camFwd * focusDist;
            const glm::vec4 focusClip = m_Views[c].LightViewProjection * glm::vec4(focusWorld, 1.0f);
            if (std::abs(focusClip.w) > 1e-6f) {
                const glm::vec3 ndc = glm::vec3(focusClip) / focusClip.w;
                const float u = ndc.x * 0.5f + 0.5f;
                const float v = 0.5f - ndc.y * 0.5f;
                const int32_t iDim = static_cast<int32_t>(std::max(m_Views[c].TableLayoutAndFlags.y, 1u));
                viewFocusPages[c] = glm::ivec2(
                    std::clamp(static_cast<int32_t>(std::floor(u * static_cast<float>(iDim))), 0, iDim - 1),
                    std::clamp(static_cast<int32_t>(std::floor(v * static_cast<float>(iDim))), 0, iDim - 1));
            }
        }
        ++m_AllocationSequence;
        const auto allocStats = AllocatePhysicalPagesPriorityTiered(
            m_PoolConfig.MaxPhysicalPages,
            m_AllocationSequence,
            m_Views,
            m_MergedRequestBits,
            m_PageTable,
            m_PhysicalTiles,
            std::span<const glm::ivec2>(viewFocusPages.data(), std::min(m_Views.size(), viewFocusPages.size())));

        VSMPageCache::CollectDirtyPhysicalTiles(m_Views, m_PageTable, m_DirtyPhysicalTiles);

        // 4. Adaptive hysteresis step-down / recovery + sustained exhaustion detection
        // Only react to genuine GPU-marked overflow on settled view layouts so Frame-0 CPU pre-warm does not oscillate dims.
        const float occupancy = static_cast<float>(allocStats.AllocatedPages) /
                                static_cast<float>(std::max(m_PoolConfig.MaxPhysicalPages, 1u));
        if (allocStats.OverflowPages > 0u) {
            if (!usedAnyBootstrap) {
                m_CalmPoolFrames = 0u;
                const bool hasLocalViews = (localViews > 0u);
                const bool localAtMax = !hasLocalViews || (m_LocalNonHeroMipBias >= 3u && m_LocalGlobalMipBias >= 3u);
                const bool dirAtMax = (clipmapCount <= 1u) || (m_DirectionalMipBias >= 4u);
                const bool freshForBias = m_HasGPURequestSnapshot && (m_LastReadbackSequence > m_LastBiasChangeSubmitSequence);
                const bool freshForStreak = freshForBias && (m_LastReadbackSequence > m_LastOverflowCountedSequence);

                bool biasIncremented = false;
                if (freshForBias) {
                    if (hasLocalViews && m_LocalNonHeroMipBias < 3u) {
                        ++m_LocalNonHeroMipBias;
                        biasIncremented = true;
                    } else if (hasLocalViews && m_LocalGlobalMipBias < 3u) {
                        ++m_LocalGlobalMipBias;
                        biasIncremented = true;
                    }
                    if (clipmapCount > 1u && m_DirectionalMipBias < 4u &&
                        (!hasLocalViews || m_LocalNonHeroMipBias >= 2u || m_LocalGlobalMipBias >= 1u)) {
                        ++m_DirectionalMipBias;
                        biasIncremented = true;
                    }
                }
                if (biasIncremented) {
                    m_LastBiasChangeSubmitSequence = m_SubmitSequence;
                    m_SevereOverflowStreak = 0u;
                }

                const uint32_t severeThreshold = std::max(8u, m_PoolConfig.MaxPhysicalPages / 4u);
                if (dirAtMax && localAtMax) {
                    if (freshForStreak) {
                        m_LastOverflowCountedSequence = m_LastReadbackSequence;
                        if (allocStats.OverflowPages > severeThreshold) {
                            ++m_SevereOverflowStreak;
                            if (m_SevereOverflowStreak >= 4u) {
                                m_ExhaustionM23FallbackRecommended = true;
                                m_FallbackCooldownFrames = 600u;
                            }
                        } else {
                            m_SevereOverflowStreak = 0u;
                            m_ExhaustionM23FallbackRecommended = false;
                        }
                    }
                } else {
                    m_SevereOverflowStreak = 0u;
                    m_ExhaustionM23FallbackRecommended = false;
                }
            }
        } else {
            m_SevereOverflowStreak = 0u;
            m_ExhaustionM23FallbackRecommended = false;
            if (m_LocalGlobalMipBias > 0u || m_LocalNonHeroMipBias > 0u) {
                if (occupancy < 0.65f) {
                    if (++m_CalmPoolFrames >= 16u) {
                        if (m_LocalGlobalMipBias > 0u) {
                            --m_LocalGlobalMipBias;
                        } else if (m_LocalNonHeroMipBias > 0u) {
                            --m_LocalNonHeroMipBias;
                        }
                        m_CalmPoolFrames = 0u;
                    }
                } else {
                    m_CalmPoolFrames = 0u;
                }
            } else if (m_DirectionalMipBias > 0u && occupancy < 0.22f) {
                if (++m_CalmPoolFrames >= 24u) {
                    --m_DirectionalMipBias;
                    m_CalmPoolFrames = 0u;
                }
            } else {
                m_CalmPoolFrames = 0u;
            }
        }
        m_ReceiverConstants.SoftShadowParams.z =
            (m_LocalGlobalMipBias > 0u || allocStats.OverflowPages > 0u) ? 1.0f : 0.0f;

        const uint32_t dirtyTotal = allocStats.DirtyPages + toroidalStripsInvalidated +
                                    m_LastInvalidation.InvalidatedPages + freedLocalEntries;
        if (!m_PageTableUploadedOnGPU ||
            !m_DirtyPhysicalTiles.empty() ||
            allocStats.NewlyAllocatedPages > 0u ||
            allocStats.EvictedPages > 0u ||
            dirtyTotal > 0u) {
            m_PageTableUploadPending = true;
        }

        m_Telemetry.Active = true;
        m_Telemetry.PhysicalPoolBudgetMB = settings.VSMPhysicalPoolBudgetMB;
        m_Telemetry.PhysicalPagesCapacity = m_PoolConfig.MaxPhysicalPages;
        m_Telemetry.PhysicalPagesAllocated = allocStats.AllocatedPages;
        m_Telemetry.RequestedPagesThisFrame = allocStats.RequestedPages;
        m_Telemetry.CachedPagesReused = allocStats.ReusedPages;
        m_Telemetry.DirtyPagesInvalidated = allocStats.DirtyPages;
        m_Telemetry.OverflowDowngradedPages = allocStats.OverflowPages;
        m_Telemetry.CacheHitRate = allocStats.RequestedPages > 0u
            ? static_cast<float>(allocStats.ReusedPages) / static_cast<float>(allocStats.RequestedPages)
            : 0.0f;
        m_Telemetry.ActiveDirectionalClipmaps = clipmapCount;
        m_Telemetry.ActiveLocalVSMViews = localViews;
        m_Telemetry.ActiveLocalMipBias = std::max(m_LocalGlobalMipBias, m_LocalNonHeroMipBias);
        m_Telemetry.ExhaustionFallbackActive = m_ExhaustionM23FallbackRecommended;

        m_MarkPagesConstants = {};
        m_MarkPagesConstants.InvViewProjectionZO = invVP;
        const glm::vec3& camPos = camera.GetPosition();
        m_MarkPagesConstants.CameraPositionAndMaxDist = glm::vec4(
            camPos.x, camPos.y, camPos.z, dirLight.MaxShadowDistance);
        m_MarkPagesConstants.ViewportAndCounts = glm::uvec4(
            std::max(viewportWidth, 1u),
            std::max(viewportHeight, 1u),
            clipmapCount,
            totalViews);
        m_MarkPagesConstants.ClipmapParams = glm::vec4(
            extent0, 2.0f, camera.GetNearClip(), camera.GetFarClip());
        const uint32_t transPacked =
            static_cast<uint32_t>(transitionFraction * 1000.0f + 0.5f) & kVSMMarkTransitionMask;
        const bool needCoarseBackup =
            settings.EnableVolumetricFog && (allocStats.OverflowPages == 0u) && (m_DirectionalMipBias == 0u);
        const uint32_t dirBiasPacked =
            (std::min(m_DirectionalMipBias, 4u) << kVSMMarkDirBiasShift) & kVSMMarkDirBiasMask;
        m_MarkPagesConstants.PoolBudgetParams = glm::uvec4(
            m_PoolConfig.MaxPhysicalPages,
            clipmapCount,
            static_cast<uint32_t>(m_PageTable.size()),
            transPacked | (needCoarseBackup ? kVSMMarkFlagRequestCoarseBackup : 0u) | dirBiasPacked);

        auto& slot = m_Slots[m_ActiveSlot];
        slot.FrameIndex = frameIndex;
        if (totalViews > 0u) {
            if (!slot.ViewDescUploadBuffer.UpdateData(m_Views.data(), static_cast<size_t>(totalViews) * sizeof(VSMViewDesc))) {
                return false;
            }
        }
        if (!slot.ReceiverConstantsBuffer.UpdateData(&m_ReceiverConstants, sizeof(VSMReceiverConstants)) ||
            !slot.MarkConstantsBuffer.UpdateData(&m_MarkPagesConstants, sizeof(VSMMarkPagesConstants))) {
            return false;
        }
        if (m_PageTableUploadPending && !m_PageTable.empty()) {
            if (!slot.PageTableUploadBuffer.UpdateData(m_PageTable.data(), m_PageTable.size() * sizeof(uint32_t))) {
                return false;
            }
        }
        if (!m_DirtyPhysicalTiles.empty()) {
            const size_t uploadCount = std::min<size_t>(m_DirtyPhysicalTiles.size(), kVSMMaxSupportedPhysicalPages);
            if (!slot.DirtyTileListUploadBuffer.UpdateData(m_DirtyPhysicalTiles.data(), uploadCount * sizeof(uint32_t))) {
                return false;
            }
        }
        return true;
    }

    void VirtualShadowMapManager::MarkSlotSubmitted(RHI::RHICompletionToken completion) {
        if (!m_Initialized) return;
        auto& slot = m_Slots[m_ActiveSlot];
        slot.Completion = completion;
        slot.SubmitSequence = ++m_SubmitSequence;
        slot.InFlight = true;
        slot.HasSubmittedReadback = true;
        m_LastSubmittedFrameIndex = m_CurrentFrameIndex;
        m_HasSubmittedAnyFrame = true;
    }

    bool VirtualShadowMapManager::ReadbackPhysicalTileForTest(uint32_t physicalTileIndex,
                                                            std::vector<uint32_t>& outTexels) const {
        outTexels.clear();
        if (!m_Initialized || !m_Device || !m_PhysicalPagePool.IsValid() ||
            physicalTileIndex >= m_PoolConfig.MaxPhysicalPages) {
            return false;
        }
        const uint32_t pageDim = m_PoolConfig.PageSizeTexels;
        const glm::uvec2 tileXY = VSMPhysicalPageToTileXY(physicalTileIndex, m_PoolConfig.TilesPerAxis);
        const uint32_t texelCount = pageDim * pageDim;

        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = static_cast<uint64_t>(texelCount) * sizeof(uint32_t);
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VSMTileReadbackTest";
        RHI::RHIBuffer readbackBuf;
        if (!readbackBuf.Init(rbDesc)) {
            return false;
        }

        if (!m_Device->WaitIdle()) {
            readbackBuf.Shutdown();
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            readbackBuf.Shutdown();
            return false;
        }

        nri::TextureRegionDesc region{};
        region.x = static_cast<nri::Dim_t>(tileXY.x * pageDim);
        region.y = static_cast<nri::Dim_t>(tileXY.y * pageDim);
        region.z = 0;
        region.width = static_cast<nri::Dim_t>(pageDim);
        region.height = static_cast<nri::Dim_t>(pageDim);
        region.depth = 1;
        region.planes = nri::PlaneBits::ALL;

        nri::TextureDataLayoutDesc layout{};
        layout.offset = 0ull;
        layout.rowPitch = pageDim * sizeof(uint32_t);
        layout.slicePitch = static_cast<uint32_t>(rbDesc.Size);

        cmd.ReadbackTextureToBuffer(*readbackBuf.GetNative(), layout, *m_PhysicalPagePool.GetNative(), region);
        cmd.TransitionTexture(
            m_PhysicalPagePool.GetNative(), RHI::RHIResourceLayout::CopySource, RHI::RHIResourceLayout::ShaderResourceStorage);
        if (!cmd.End() || !cmd.Submit() || !m_Device->WaitIdle()) {
            cmd.Shutdown();
            readbackBuf.Shutdown();
            return false;
        }
        cmd.Shutdown();

        void* mapped = readbackBuf.Map();
        if (!mapped) {
            readbackBuf.Shutdown();
            return false;
        }
        outTexels.resize(texelCount);
        std::memcpy(outTexels.data(), mapped, texelCount * sizeof(uint32_t));
        readbackBuf.Unmap();
        readbackBuf.Shutdown();
        return true;
    }

    bool VirtualShadowMapManager::ReadbackDirtyPyramidRootFlagsForTest(std::vector<uint32_t>& outViewRootDirty) const {
        outViewRootDirty.clear();
        if (!m_Initialized || !m_Device || !m_DirtyPyramidBuffer.IsValid() || m_Views.empty()) {
            return false;
        }
        const size_t viewCount = std::min<size_t>(m_Views.size(), kVSMMaxTotalViews);
        if (m_DirtyPhysicalTiles.empty()) {
            // DirtyPyramid pass short-circuits on clean frames without dirty tiles, so the root flags are guaranteed 0.
            outViewRootDirty.assign(viewCount, 0u);
            return true;
        }
        const uint64_t totalBytes = static_cast<uint64_t>(viewCount) * kVSMDirtyPyramidEntriesPerView * sizeof(uint32_t);
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = totalBytes;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VSMDirtyPyramidReadbackTest";
        RHI::RHIBuffer readbackBuf;
        if (!readbackBuf.Init(rbDesc)) {
            return false;
        }
        if (!m_Device->WaitIdle()) {
            readbackBuf.Shutdown();
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            readbackBuf.Shutdown();
            return false;
        }
        cmd.TransitionBuffer(m_DirtyPyramidBuffer.GetNative(), RHI::RHIAccess::ShaderResourceRead, RHI::RHIAccess::CopySource);
        cmd.CopyBuffer(*readbackBuf.GetNative(), 0ull, *m_DirtyPyramidBuffer.GetNative(), 0ull, totalBytes);
        cmd.TransitionBuffer(m_DirtyPyramidBuffer.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceRead);
        if (!cmd.End() || !cmd.Submit() || !m_Device->WaitIdle()) {
            cmd.Shutdown();
            readbackBuf.Shutdown();
            return false;
        }
        cmd.Shutdown();

        void* mapped = readbackBuf.Map();
        if (!mapped) {
            readbackBuf.Shutdown();
            return false;
        }
        const auto* words = static_cast<const uint32_t*>(mapped);
        outViewRootDirty.resize(viewCount, 0u);
        for (size_t vi = 0u; vi < viewCount; ++vi) {
            outViewRootDirty[vi] = words[vi * kVSMDirtyPyramidEntriesPerView + kVSMDirtyPyramidMipOffsets[kVSMDirtyPyramidMipCount - 1u]];
        }
        readbackBuf.Unmap();
        readbackBuf.Shutdown();
        return true;
    }

    bool VirtualShadowMapManager::ReadbackPageTableForTest(std::vector<uint32_t>& outEntries) const {
        outEntries.clear();
        if (!m_Initialized || !m_Device || !m_VirtualPageTableBuffer.IsValid() || m_PageTable.empty()) {
            return false;
        }
        const size_t entryCount = std::min<size_t>(m_PageTable.size(), kVSMPageTableMaxEntries);
        const uint64_t totalBytes = static_cast<uint64_t>(entryCount) * sizeof(uint32_t);
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = totalBytes;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VSMPageTableReadbackTest";
        RHI::RHIBuffer readbackBuf;
        if (!readbackBuf.Init(rbDesc)) {
            return false;
        }
        if (!m_Device->WaitIdle()) {
            readbackBuf.Shutdown();
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            readbackBuf.Shutdown();
            return false;
        }
        cmd.TransitionBuffer(m_VirtualPageTableBuffer.GetNative(), RHI::RHIAccess::ShaderResourceRead, RHI::RHIAccess::CopySource);
        cmd.CopyBuffer(*readbackBuf.GetNative(), 0ull, *m_VirtualPageTableBuffer.GetNative(), 0ull, totalBytes);
        cmd.TransitionBuffer(m_VirtualPageTableBuffer.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceRead);
        if (!cmd.End() || !cmd.Submit() || !m_Device->WaitIdle()) {
            cmd.Shutdown();
            readbackBuf.Shutdown();
            return false;
        }
        cmd.Shutdown();

        void* mapped = readbackBuf.Map();
        if (!mapped) {
            readbackBuf.Shutdown();
            return false;
        }
        const auto* words = static_cast<const uint32_t*>(mapped);
        outEntries.assign(words, words + entryCount);
        readbackBuf.Unmap();
        readbackBuf.Shutdown();
        return true;
    }

} // namespace Kite
