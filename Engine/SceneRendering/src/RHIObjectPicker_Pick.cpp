#include "RHIObjectPickerInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    void RHIObjectPicker::RenderPickingPass(const RenderWorld& world,
                                            const PerspectiveCamera& camera,
                                            uint32_t width, uint32_t height,
                                            MaterialTextureCache* textures,
                                            const LODPickSnapshot* lodSnapshot) {
        m_HasRendered = false;
        m_LastPickEntries.clear();
        m_LastContext = {};
        m_LastDrawCallCount = 0;
        m_LastRenderedEntityCount = 0;

        if (!m_Initialized || !m_Pipelines[0] || !m_SkinnedPipelines[0] || !m_ParticleMeshPipelines[0] || !m_DescriptorPool.IsValid() || !m_Device) return;
        if (width == 0 || height == 0) return;

        Resize(width, height);
        if (m_Width != width || m_Height != height) return;
        if (!m_PickingTexture || !m_PickingTexture->IsValid()) return;
        if (!m_DepthTexture || !m_DepthTexture->IsValid()) return;

        std::vector<std::shared_ptr<const RHI::RHITexture>> keepAliveTextures;
        std::vector<nri::Texture*> albedoTransitions;
        std::unordered_set<const nri::Texture*> seenAlbedoTransitions;
        std::unordered_map<uint64_t, nri::DescriptorSet*> frameAlbedoSets;
        size_t nextAlbedoSlot = 0;

        auto packHandleKey = [](const RHI::RHIResourceHandle& handle) -> uint64_t {
            return (static_cast<uint64_t>(handle.Epoch & 0xFFFFu) << 48u) ^
                   (static_cast<uint64_t>(handle.Slot & 0xFFFFFFu) << 24u) ^
                   static_cast<uint64_t>(handle.Generation);
        };

        auto resolveMaterialPickState = [&](const RenderMaterialData& matData,
                                            size_t& outCullIdx,
                                            uint32_t& outFlags,
                                            float& outAlphaCutoff,
                                            float& outBaseAlpha,
                                            glm::vec4& outUVScaleOffset,
                                            glm::vec4& outTileOffset,
                                            nri::DescriptorSet*& outAlbedoSet) {
            outCullIdx = CullModeIndex(CullMode::None);
            outFlags = 0u;
            outAlphaCutoff = 0.5f;
            outBaseAlpha = 1.0f;
            outUVScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
            outTileOffset = glm::vec4(matData.TileScale.x, 0.0f, 0.0f, 0.0f);
            outAlbedoSet = m_DefaultAlbedoSet;

            const ResolvedSurface surface = MaterialResolver::Resolve(matData);
            if (!surface.Valid) return;

            outCullIdx = CullModeIndex(surface.Cull);
            outBaseAlpha = surface.BaseColor.a;
            if (surface.AuthoredMaterial) {
                outFlags |= kPickFlagAuthoredUVTransform;
                outUVScaleOffset = glm::vec4(surface.UVScale, surface.UVOffset);
            }
            if (surface.Surface != SurfaceType::Cutout) {
                return;
            }

            outFlags |= kPickFlagCutout;
            outAlphaCutoff = surface.AlphaCutoff;
            if ((surface.TextureFlags & 1u) == 0u) {
                return;
            }

            std::shared_ptr<const RHI::RHITexture> albedo = surface.Textures[0].Native;
            if (!albedo && textures && !surface.Textures[0].Path.empty()) {
                albedo = textures->Get(surface.Textures[0].Path, true);
            }
            if (!albedo || !albedo->IsValid() || !albedo->GetSRV()) {
                return;
            }

            const RHI::RHIResourceHandle handle = albedo->GetHandle();
            const uint64_t key = packHandleKey(handle);
            nri::DescriptorSet* resolvedSet = nullptr;
            if (const auto found = frameAlbedoSets.find(key); found != frameAlbedoSets.end()) {
                resolvedSet = found->second;
            } else {
                const size_t slotIdx = nextAlbedoSlot++;
                if (slotIdx >= m_AlbedoSlots.size()) {
                    nri::DescriptorSet* allocSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
                    if (!allocSet) {
                        nextAlbedoSlot--;
                        return;
                    }
                    m_AlbedoSlots.push_back({ {}, allocSet });
                }
                auto& slot = m_AlbedoSlots[slotIdx];
                if (slot.BoundSRV != handle) {
                    if (!m_DescriptorPool.UpdateTexture(slot.Set, 0, 0, albedo->GetSRV())) {
                        return;
                    }
                    slot.BoundSRV = handle;
                }
                resolvedSet = slot.Set;
                frameAlbedoSets.emplace(key, resolvedSet);
            }

            if (resolvedSet) {
                outFlags |= kPickFlagHasAlbedoMap;
                outAlbedoSet = resolvedSet;
                if (seenAlbedoTransitions.insert(albedo->GetNative()).second) {
                    albedoTransitions.push_back(albedo->GetNative());
                }
                keepAliveTextures.push_back(std::move(albedo));
            }
        };

        std::vector<PickDrawCmd> drawCommands;
        drawCommands.reserve(world.Meshes.size() + world.Skins.size() * 2u);

        const LODSelectionPolicy defaultLODPolicy{};
        const glm::mat4 cameraView = camera.GetViewMatrix();
        const glm::mat4 cameraProjZO = camera.GetProjectionMatrixZO();
        const float cameraNearClip = camera.GetNearClip();

        for (const auto& meshInst : world.Meshes) {
            const auto* meshRec = world.FindMeshRecord(meshInst);
            const auto& nativeView = meshRec ? meshRec->NativeView : nullptr;
            if (!nativeView || !nativeView->IsValid()) continue;
            m_LastPickEntries.push_back({ meshInst.EntityID, meshInst.StableUUID });
            const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());

            uint32_t primaryLOD = 0u;
            std::optional<uint32_t> outgoingLOD;
            glm::vec4 incomingDither(0.0f);
            glm::vec4 outgoingDither(0.0f);
            const uint32_t lodCount = nativeView->GetLODCount();
            if (lodCount > 1u) {
                if (lodSnapshot) {
                    const TemporalObjectKey objKey = MakeTemporalObjectKey(meshInst.EntityID, meshInst.StableUUID);
                    if (const auto it = lodSnapshot->Objects.find(objKey); it != lodSnapshot->Objects.end()) {
                        const LODSelectionResult& sel = it->second;
                        primaryLOD = std::min(sel.PrimaryLOD, lodCount - 1u);
                        if (sel.IsTransitioning && lodSnapshot->TemporalDitherEnabled && sel.OutgoingLOD < lodCount) {
                            outgoingLOD = sel.OutgoingLOD;
                            const float seedF = static_cast<float>(sel.TransitionSeed & 255u);
                            incomingDither = glm::vec4(1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                            outgoingDither = glm::vec4(-1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                        }
                    }
                } else {
                    const auto& slices = nativeView->GetLODSlices();
                    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(slices.size(), kMaxDiscreteLODLevels));
                    std::array<LODLevelMetrics, kMaxDiscreteLODLevels> metrics{};
                    for (uint32_t li = 0u; li < count; ++li) {
                        metrics[li] = { slices[li].IndexCount, slices[li].RelativeError, slices[li].ObjectSpaceError };
                    }
                    const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                        nativeView->GetBoundingMin(), nativeView->GetBoundingMax(), meshInst.WorldTransform);
                    const LODCoverageMetrics coverage = ComputeProjectedLODCoverage(
                        sphere, cameraView, cameraProjZO, cameraNearClip, width, height, defaultLODPolicy);
                    primaryLOD = SelectLODTargetWithHysteresis(
                        coverage, sphere, std::span<const LODLevelMetrics>(metrics.data(), count),
                        cameraProjZO, height, std::nullopt, defaultLODPolicy);
                }
            }

            PickDrawCmd cmd;
            cmd.PickSlot = pickSlot;
            cmd.WorldTransform = meshInst.WorldTransform;
            cmd.Mesh = nativeView;
            cmd.LODIndex = primaryLOD;
            cmd.LODDitherParams = incomingDither;
            cmd.IsSkinned = false;
            resolveMaterialPickState(world.GetMaterialRecord(meshInst), cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                     cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
            if (outgoingLOD.has_value()) {
                PickDrawCmd companion = cmd;
                companion.LODIndex = *outgoingLOD;
                companion.LODDitherParams = outgoingDither;
                drawCommands.push_back(std::move(cmd));
                drawCommands.push_back(std::move(companion));
            } else {
                drawCommands.push_back(std::move(cmd));
            }
            ++m_LastRenderedEntityCount;
        }

        bool hasSkinnedDraws = false;
        std::vector<size_t> visibleSkinIndices;
        visibleSkinIndices.reserve(world.Skins.size());
        for (size_t skinIdx = 0; skinIdx < world.Skins.size(); ++skinIdx) {
            const auto& skin = world.Skins[skinIdx];
            if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid() || skin.CurrPalette.empty()) continue;
            visibleSkinIndices.push_back(skinIdx);
        }

        bool skinningPoolBegan = false;
        nri::Descriptor* activeSkinDrawCBV = nullptr;
        if (!visibleSkinIndices.empty()) {
            if (!m_SkinningPalettePool.IsValid() || !m_SkinningPalettePool.BeginFrame()) {
                return;
            }
            skinningPoolBegan = true;

            for (const size_t skinIdx : visibleSkinIndices) {
                const auto& skin = world.Skins[skinIdx];
                static_assert(sizeof(RenderPackedBoneMatrix3x4) == sizeof(glm::vec4) * 3u);
                static_assert(sizeof(RenderActiveMorphWeight) == sizeof(RHI::RHIMorphActiveWeight));
                const std::span<const glm::vec4> currRows(
                    &skin.CurrPalette[0].Row0, skin.CurrPalette.size() * 3u);

                RHI::RHISkinMorphParams morphParams{};
                std::vector<RHI::RHIMorphActiveWeight> activeWeights;
                bool useMorph = false;
                const auto morphSourceView = skin.NativeView
                    ? skin.NativeView
                    : ((!skin.LODEntries.empty() && skin.LODEntries[0].NativeView) ? skin.LODEntries[0].NativeView : nullptr);
                if (!skin.ActiveMorphWeights.empty() && morphSourceView && morphSourceView->HasMorphDeltas()) {
                    RHI::RHIMorphDeltaAllocation morphAlloc{};
                    if (m_MorphDeltaArena.EnsureMeshUploaded(
                            morphSourceView->GetMorphSourceId(), morphSourceView->GetMorphDeltas(), morphAlloc) &&
                        morphAlloc.Valid) {
                        const size_t wCount = std::min<size_t>(
                            skin.ActiveMorphWeights.size(), RHI::RHISkinningPalettePool::kMaxActiveMorphTargetsPerDraw);
                        activeWeights.resize(wCount);
                        std::memcpy(activeWeights.data(), skin.ActiveMorphWeights.data(),
                                    wCount * sizeof(RHI::RHIMorphActiveWeight));
                        morphParams.MorphDeltaBaseOffset = morphAlloc.BaseDeltaOffset;
                        morphParams.ActiveWeights = activeWeights;
                        morphParams.HasPrevMorphWeights = skin.HasPrevMorphWeights;
                        useMorph = true;
                    }
                }

                const auto alloc = m_SkinningPalettePool.AppendActorPalette(
                    currRows, {}, static_cast<uint32_t>(skin.CurrPalette.size()), false, nullptr,
                    useMorph ? &morphParams : nullptr,
                    static_cast<RHI::RHISkinningMode>(skin.SkinningMode),
                    skin.HybridDQSBlendFactor);
                if (!alloc.Valid) continue;

                m_LastPickEntries.push_back({ skin.EntityID, skin.StableUUID });
                const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());
                ++m_LastRenderedEntityCount;
                hasSkinnedDraws = true;

                std::shared_ptr<const RHI::RHISkinnedMeshView> primarySkinView = skin.NativeView;
                std::shared_ptr<const RHI::RHISkinnedMeshView> outgoingSkinView;
                glm::vec4 incomingDither(0.0f);
                glm::vec4 outgoingDither(0.0f);

                if (!skin.LockSelectedLOD && skin.LODEntries.size() > 1u) {
                    if (lodSnapshot) {
                        const TemporalObjectKey objKey = MakeTemporalObjectKey(skin.EntityID, skin.StableUUID);
                        if (const auto it = lodSnapshot->Objects.find(objKey); it != lodSnapshot->Objects.end()) {
                            const LODSelectionResult& sel = it->second;
                            if (sel.PrimaryLOD < skin.LODEntries.size() &&
                                skin.LODEntries[sel.PrimaryLOD].NativeView &&
                                skin.LODEntries[sel.PrimaryLOD].NativeView->IsValid()) {
                                primarySkinView = skin.LODEntries[sel.PrimaryLOD].NativeView;
                            }
                            if (sel.IsTransitioning && lodSnapshot->TemporalDitherEnabled &&
                                sel.OutgoingLOD < skin.LODEntries.size() &&
                                skin.LODEntries[sel.OutgoingLOD].NativeView &&
                                skin.LODEntries[sel.OutgoingLOD].NativeView->IsValid()) {
                                outgoingSkinView = skin.LODEntries[sel.OutgoingLOD].NativeView;
                                const float seedF = static_cast<float>(sel.TransitionSeed & 255u);
                                incomingDither = glm::vec4(1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                                outgoingDither = glm::vec4(-1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                            }
                        }
                    } else {
                        const uint32_t count = static_cast<uint32_t>(std::min<size_t>(skin.LODEntries.size(), kMaxDiscreteLODLevels));
                        std::array<LODLevelMetrics, kMaxDiscreteLODLevels> metrics{};
                        for (uint32_t li = 0u; li < count; ++li) {
                            const auto& entry = skin.LODEntries[li];
                            metrics[li] = {
                                (entry.NativeView && entry.NativeView->IsValid()) ? entry.NativeView->GetIndexCount() : 0u,
                                entry.RelativeError,
                                entry.ObjectSpaceError
                            };
                        }
                        const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                            primarySkinView->GetBoundingMin(), primarySkinView->GetBoundingMax(), skin.WorldTransform);
                        const LODCoverageMetrics coverage = ComputeProjectedLODCoverage(
                            sphere, cameraView, cameraProjZO, cameraNearClip, width, height, defaultLODPolicy);
                        const uint32_t selectedLOD = SelectLODTargetWithHysteresis(
                            coverage, sphere, std::span<const LODLevelMetrics>(metrics.data(), count),
                            cameraProjZO, height, std::nullopt, defaultLODPolicy);
                        if (selectedLOD < skin.LODEntries.size() &&
                            skin.LODEntries[selectedLOD].NativeView &&
                            skin.LODEntries[selectedLOD].NativeView->IsValid()) {
                            primarySkinView = skin.LODEntries[selectedLOD].NativeView;
                        }
                    }
                }

                RenderMaterialData fallbackMat{};
                if (!skin.SubmeshMaterials.empty()) fallbackMat = skin.SubmeshMaterials[0];
                else fallbackMat.AlbedoColor = skin.Color;

                auto emitSkinView = [&](const std::shared_ptr<const RHI::RHISkinnedMeshView>& viewPtr, const glm::vec4& ditherParams) {
                    if (!viewPtr || !viewPtr->IsValid()) return;
                    const size_t submeshCount = std::max<size_t>(1, viewPtr->GetSubmeshCount());
                    for (size_t subIdx = 0; subIdx < submeshCount; ++subIdx) {
                        const RenderMaterialData& subMat = (subIdx < skin.SubmeshMaterials.size())
                            ? skin.SubmeshMaterials[subIdx]
                            : fallbackMat;

                        PickDrawCmd cmd;
                        cmd.PickSlot = pickSlot;
                        cmd.WorldTransform = skin.WorldTransform;
                        cmd.SkinnedMesh = viewPtr;
                        cmd.SubmeshIndex = static_cast<uint32_t>(subIdx);
                        cmd.SkinDrawCBOffset = alloc.DrawCBOffsetBytes;
                        cmd.LODDitherParams = ditherParams;
                        cmd.IsSkinned = true;
                        resolveMaterialPickState(subMat, cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                                 cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
                        drawCommands.push_back(std::move(cmd));
                    }
                };
                emitSkinView(primarySkinView, incomingDither);
                if (outgoingSkinView) {
                    emitSkinView(outgoingSkinView, outgoingDither);
                }
            }

            if (hasSkinnedDraws) {
                if (!m_SkinningPalettePool.FlushToGPU()) {
                    m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
                nri::Descriptor* paletteSRV = m_SkinningPalettePool.GetActivePaletteSRV();
                nri::Descriptor* morphDeltaSRV = m_MorphDeltaArena.GetArenaSRV();
                nri::Descriptor* morphWeightsSRV = m_SkinningPalettePool.GetActiveMorphWeightsSRV();
                activeSkinDrawCBV = m_SkinningPalettePool.GetActiveDrawConstantsCBV();
                if (!paletteSRV || !morphDeltaSRV || !morphWeightsSRV || !activeSkinDrawCBV) {
                    m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
                const auto& resources = m_Device->GetResources();
                const auto paletteHandle = resources.AcquireNative(paletteSRV).GetHandle();
                const auto deltaHandle = resources.AcquireNative(morphDeltaSRV).GetHandle();
                const auto weightHandle = resources.AcquireNative(morphWeightsSRV).GetHandle();
                if (m_BoundSkinningSRVs[0] != paletteHandle ||
                    m_BoundSkinningSRVs[1] != deltaHandle ||
                    m_BoundSkinningSRVs[2] != weightHandle) {
                    if (!m_DescriptorPool.UpdateStructuredBuffer(m_SkinningPaletteSet, 0, 0, paletteSRV) ||
                        !m_DescriptorPool.UpdateStructuredBuffer(m_SkinningPaletteSet, 0, 1, morphDeltaSRV) ||
                        !m_DescriptorPool.UpdateStructuredBuffer(m_SkinningPaletteSet, 0, 2, morphWeightsSRV)) {
                        m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                        return;
                    }
                    m_BoundSkinningSRVs = { paletteHandle, deltaHandle, weightHandle };
                }
            } else {
                m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                skinningPoolBegan = false;
            }
        }

        bool hasParticleMeshDraws = false;
        if (world.VFX.HasOpaqueMeshes()) {
            std::vector<VFXRenderParticle> vfxParticles;
            std::vector<uint32_t> vfxIndices;
            std::vector<VFXEmitterHeader> vfxHeaders;
            std::vector<VFXDrawConstants> vfxDrawCBs;
            uint32_t pCursor = 0, iCursor = 0, hCursor = 0;

            for (const auto& batch : world.VFX.Batches) {
                if (!batch.IsOpaqueOrCutoutMesh || batch.GeometryMode != VFXGeometryMode::Mesh ||
                    batch.ParticleCount == 0 || !batch.MeshView || !batch.MeshView->IsValid() ||
                    batch.HeaderIndex >= world.VFX.EmitterHeaders.size() ||
                    batch.ParticleOffset + batch.ParticleCount > world.VFX.Particles.size()) {
                    continue;
                }
                m_LastPickEntries.push_back({ batch.EntityID, UUID(batch.EntityUUID) });
                const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());
                ++m_LastRenderedEntityCount;

                const uint32_t drawIdx = static_cast<uint32_t>(vfxDrawCBs.size());
                vfxParticles.insert(vfxParticles.end(),
                    world.VFX.Particles.begin() + batch.ParticleOffset,
                    world.VFX.Particles.begin() + batch.ParticleOffset + batch.ParticleCount);
                for (uint32_t k = 0; k < batch.ParticleCount; ++k) vfxIndices.push_back(k);
                vfxHeaders.push_back(world.VFX.EmitterHeaders[batch.HeaderIndex]);

                VFXDrawConstants cb{};
                cb.EmitterHeaderIdx = hCursor;
                cb.BaseParticleOffset = pCursor;
                cb.BaseIndexOffset = iCursor;
                vfxDrawCBs.push_back(cb);
                pCursor += batch.ParticleCount;
                iCursor += batch.ParticleCount;
                hCursor += 1u;

                PickDrawCmd cmd;
                cmd.PickSlot = pickSlot;
                cmd.WorldTransform = glm::mat4(1.0f);
                cmd.Mesh = batch.MeshView;
                cmd.IsParticleMesh = true;
                cmd.ParticleCount = batch.ParticleCount;
                cmd.VFXDrawCBOffset = drawIdx * static_cast<uint32_t>(sizeof(VFXDrawConstants));
                cmd.CullIdx = CullModeIndex(CullMode::None);
                cmd.BaseAlpha = batch.Material.BaseColor.a;
                cmd.UVScaleOffset = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                cmd.Flags |= kPickFlagAuthoredUVTransform;
                cmd.AlbedoSet = m_DefaultAlbedoSet;
                if (batch.Material.AlphaCutoff > 0.0f) {
                    cmd.Flags |= kPickFlagCutout;
                    cmd.AlphaCutoff = batch.Material.AlphaCutoff;
                    if (batch.Material.UseTexture && textures && !batch.Material.TexturePath.empty()) {
                        if (auto albedo = textures->Get(batch.Material.TexturePath, true);
                            albedo && albedo->IsValid() && albedo->GetSRV()) {
                            const size_t slotIdx = nextAlbedoSlot++;
                            if (slotIdx >= m_AlbedoSlots.size()) {
                                if (nri::DescriptorSet* allocSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0)) {
                                    m_AlbedoSlots.push_back({ {}, allocSet });
                                }
                            }
                            if (slotIdx < m_AlbedoSlots.size()) {
                                auto& slot = m_AlbedoSlots[slotIdx];
                                const auto handle = albedo->GetHandle();
                                if (slot.BoundSRV != handle) {
                                    if (m_DescriptorPool.UpdateTexture(slot.Set, 0, 0, albedo->GetSRV())) {
                                        slot.BoundSRV = handle;
                                    }
                                }
                                cmd.AlbedoSet = slot.Set;
                                cmd.Flags |= kPickFlagHasAlbedoMap;
                                if (seenAlbedoTransitions.insert(albedo->GetNative()).second) {
                                    albedoTransitions.push_back(albedo->GetNative());
                                }
                                keepAliveTextures.push_back(std::move(albedo));
                            }
                        }
                    }
                }
                drawCommands.push_back(std::move(cmd));
                hasParticleMeshDraws = true;
            }

            if (hasParticleMeshDraws) {
                if (!EnsureVFXBuffers(static_cast<uint32_t>(vfxParticles.size()),
                        static_cast<uint32_t>(vfxIndices.size()),
                        static_cast<uint32_t>(vfxHeaders.size()),
                        static_cast<uint32_t>(vfxDrawCBs.size())) ||
                    !m_VFXParticlesBuffer.UpdateData(vfxParticles.data(), vfxParticles.size() * sizeof(VFXRenderParticle)) ||
                    !m_VFXIndicesBuffer.UpdateData(vfxIndices.data(), vfxIndices.size() * sizeof(uint32_t)) ||
                    !m_VFXHeadersBuffer.UpdateData(vfxHeaders.data(), vfxHeaders.size() * sizeof(VFXEmitterHeader)) ||
                    !m_VFXDrawCBVBuffer.UpdateData(vfxDrawCBs.data(), vfxDrawCBs.size() * sizeof(VFXDrawConstants))) {
                    if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
            }
        }

        if (!m_CommandBuffer.Begin()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }

        // Transition picking color/depth targets and sampled cutout albedo textures cleanly before BeginRendering
        for (nri::Texture* albedoNative : albedoTransitions) {
            m_CommandBuffer.TransitionTexture(albedoNative, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
        }
        m_CommandBuffer.TransitionTexture(m_PickingTexture->GetNative(),
            m_PickingTextureLayout, RHI::RHIResourceLayout::ColorAttachment);
        m_CommandBuffer.TransitionTexture(m_DepthTexture->GetNative(),
            RHI::RHIResourceLayout::DepthStencilRead,
            RHI::RHIResourceLayout::DepthStencilWrite);

        nri::AttachmentDesc colorAttachment = {};
        colorAttachment.descriptor = m_PickingTexture->GetRTV();
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.ui = { 0u, 0u, 0u, 0u };

        nri::AttachmentDesc depthAttachment = {};
        depthAttachment.descriptor = m_DepthTexture->GetDSV();
        depthAttachment.loadOp = nri::LoadOp::CLEAR;
        depthAttachment.storeOp = nri::StoreOp::STORE;
        depthAttachment.clearValue.depthStencil.depth = 0.0f;
        depthAttachment.clearValue.depthStencil.stencil = 0;

        nri::RenderingDesc renderingDesc = {};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        renderingDesc.depth = depthAttachment;

        m_CommandBuffer.BeginRendering(renderingDesc);

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
        m_CommandBuffer.SetViewport(vp);

        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height) };
        m_CommandBuffer.SetScissors(&scissor, 1);

        m_CommandBuffer.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        m_DescriptorPool.Bind(m_CommandBuffer.GetNative());
        if (hasSkinnedDraws && m_SkinningPaletteSet) {
            RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 1, m_SkinningPaletteSet);
        }
        if (hasParticleMeshDraws && m_VFXSpace7Set) {
            RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 2, m_VFXSpace7Set);
        }

        const glm::mat4 vpZO = camera.GetViewProjectionMatrixZO();
        nri::Pipeline* boundPipeline = nullptr;
        nri::DescriptorSet* boundAlbedoSet = nullptr;
        uint32_t boundSkinCBOffset = UINT32_MAX;
        uint32_t boundVFXCBOffset = UINT32_MAX;
        const RHI::RHIMeshView* boundMesh = nullptr;
        const RHI::RHISkinnedMeshView* boundSkinnedMesh = nullptr;

        for (const auto& cmd : drawCommands) {
            nri::Pipeline* targetPipeline = cmd.IsSkinned
                ? m_SkinnedPipelines[cmd.CullIdx]
                : (cmd.IsParticleMesh ? m_ParticleMeshPipelines[cmd.CullIdx] : m_Pipelines[cmd.CullIdx]);
            if (!targetPipeline) continue;
            if (boundPipeline != targetPipeline) {
                m_CommandBuffer.SetPipeline(targetPipeline);
                boundPipeline = targetPipeline;
            }
            if (cmd.AlbedoSet && boundAlbedoSet != cmd.AlbedoSet) {
                RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 0, cmd.AlbedoSet);
                boundAlbedoSet = cmd.AlbedoSet;
            }

            RHIObjectIDPushConstants pushConsts;
            pushConsts.ModelViewProjection = cmd.IsParticleMesh ? vpZO : (vpZO * cmd.WorldTransform);
            pushConsts.EntityID = cmd.PickSlot;
            pushConsts.Flags = cmd.Flags;
            pushConsts.AlphaCutoff = cmd.AlphaCutoff;
            pushConsts.BaseAlpha = cmd.BaseAlpha;
            pushConsts.UVScaleOffset = cmd.UVScaleOffset;
            pushConsts.TileOffset = cmd.TileOffset;
            pushConsts.Reserved = cmd.LODDitherParams;
            m_CommandBuffer.SetRootConstants(0, &pushConsts, sizeof(pushConsts));

            if (cmd.IsSkinned) {
                if (!activeSkinDrawCBV) continue;
                if (boundSkinCBOffset != cmd.SkinDrawCBOffset) {
                    m_CommandBuffer.SetRootDescriptor(0, activeSkinDrawCBV, cmd.SkinDrawCBOffset);
                    boundSkinCBOffset = cmd.SkinDrawCBOffset;
                }
                if (boundSkinnedMesh != cmd.SkinnedMesh.get()) {
                    cmd.SkinnedMesh->Bind(m_CommandBuffer);
                    boundSkinnedMesh = cmd.SkinnedMesh.get();
                    boundMesh = nullptr;
                }
                cmd.SkinnedMesh->DrawSubmesh(m_CommandBuffer, cmd.SubmeshIndex, 1u);
                ++m_LastDrawCallCount;
            } else if (cmd.IsParticleMesh) {
                if (boundVFXCBOffset != cmd.VFXDrawCBOffset) {
                    m_CommandBuffer.SetRootDescriptor(1, m_VFXDrawCBVBuffer.GetCBV(), cmd.VFXDrawCBOffset);
                    boundVFXCBOffset = cmd.VFXDrawCBOffset;
                }
                if (boundMesh != cmd.Mesh.get()) {
                    cmd.Mesh->Bind(m_CommandBuffer);
                    boundMesh = cmd.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                cmd.Mesh->Draw(m_CommandBuffer, cmd.ParticleCount);
                ++m_LastDrawCallCount;
            } else {
                if (boundMesh != cmd.Mesh.get()) {
                    cmd.Mesh->Bind(m_CommandBuffer);
                    boundMesh = cmd.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                cmd.Mesh->DrawLOD(m_CommandBuffer, cmd.LODIndex);
                m_LastDrawCallCount += static_cast<uint32_t>(cmd.Mesh->GetSubmeshCount());
            }
        }

        m_CommandBuffer.EndRendering();

        // NRI host-image readback requires GENERAL/HOST_READ on every backend.
        RHI::RHIBarrierGroup hostRead;
        hostRead.AddTexture(RHI::RHITextureBarrier(m_PickingTexture->GetNative(),
            RHI::RHIResourceLayout::ColorAttachment, RHI::RHIResourceLayout::General,
            RHI::RHIAccess::ColorAttachment, RHI::RHIAccess::HostRead,
            RHI::RHIPipelineStage::ColorAttachment, RHI::RHIPipelineStage::Host));
        m_CommandBuffer.PipelineBarrier(hostRead);
        m_CommandBuffer.TransitionTexture(m_DepthTexture->GetNative(),
            RHI::RHIResourceLayout::DepthStencilWrite, RHI::RHIResourceLayout::DepthStencilRead);

        if (!m_CommandBuffer.End()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }
        auto* queue = m_Device->GetGraphicsQueue();
        if (!m_CommandBuffer.Submit(queue) || !m_Device->WaitIdle()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }
        if (skinningPoolBegan) {
            m_SkinningPalettePool.EndFrame(m_Device->GetLastSubmittedToken());
        }

        if (!m_CommandBuffer.Reset()) return;

        m_PickingTextureLayout = RHI::RHIResourceLayout::General;
        m_LastContext.Width = width;
        m_LastContext.Height = height;
        m_LastContext.SceneInstanceID = world.SceneInstanceID;
        m_LastContext.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        m_LastContext.SceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
        m_LastContext.DeviceEpoch = m_Device->GetEpoch();
        m_HasRendered = true;
    }

} // namespace Kite
