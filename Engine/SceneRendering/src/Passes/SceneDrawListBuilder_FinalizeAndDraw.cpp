#include "SceneDrawListBuilderInternal.hpp"

namespace Kite::Passes {
    using namespace RHI;
    using namespace Kite::Passes::Detail;


    bool SceneDrawListBuilder::FinalizeCulledMaterialRecords(SceneDrawList& list,
                                                           bool includeTransparent,
                                                           const SceneDrawPrepareContext& ctx,
                                                           ViewContext& viewCtx) const {
        if (!ctx.MaterialTextures) return false;
        std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)> builtinTextures;
        std::array<std::shared_ptr<const RHITexture>, 16> inlineCustomTextures{};
        std::vector<std::shared_ptr<const RHITexture>> overflowCustomTextures;
        for (auto& culled : list.CulledMaterialRecords) {
            if (culled.Transparent && !includeTransparent) continue;
            if (culled.UseCustomShader) {
                std::span<std::shared_ptr<const RHITexture>> customSpan;
                if (culled.TextureRequests.size() <= inlineCustomTextures.size()) {
                    customSpan = std::span<std::shared_ptr<const RHITexture>>(inlineCustomTextures.data(), culled.TextureRequests.size());
                } else {
                    overflowCustomTextures.resize(culled.TextureRequests.size());
                    customSpan = overflowCustomTextures;
                }
                if (!ResolveCustomTextureRequests(culled.Surface, culled.TextureRequests, ctx.MaterialTextures,
                                                  ctx.FeedbackFilter, viewCtx, customSpan)) {
                    return false;
                }
            } else {
                uint32_t effectiveFlags = culled.Surface.TextureFlags;
                if (!ResolveBuiltinTextureBindings(culled.Surface, ctx.MaterialTextures, ctx.FeedbackFilter,
                                                   builtinTextures, effectiveFlags)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::BuildDDGICaptureDraws(std::span<DrawItem> opaqueQueue,
                                                     std::span<DrawItem> culledOpaqueQueue,
                                                     const BuiltinMaterialBindContext& ctx,
                                                     const RHIPipelineLayout& forwardLayout,
                                                     RHIDescriptorPool& forwardPool,
                                                     std::vector<DDGICaptureDraw>& outDraws,
                                                     std::string* outError,
                                                     bool useCoarseLOD) {
        outDraws.clear();
        outDraws.reserve(opaqueQueue.size() + culledOpaqueQueue.size());
        size_t captureCustomDrawIdx = 0;
        const auto& materialDraws = ActiveMaterialDraws();
        auto& ddgiCaptureDraws = ActiveDDGICaptureDraws();
        auto appendDraws = [&](std::span<DrawItem> source, bool allowPreparedMaterial) -> bool {
            for (auto& item : source) {
                if (item.LODDitherParams.x < -0.5f) continue;
                if (item.IsSkinned) {
                    if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                } else if (!item.Mesh || !item.Mesh->IsValid()) {
                    continue;
                }
                DDGICaptureDraw draw{};
                draw.IsSkinned = item.IsSkinned;
                if (item.IsSkinned) {
                    draw.SkinnedMesh = item.SkinnedMesh.get();
                    draw.SubmeshIndex = item.SubmeshIndex;
                    draw.SkinDrawCBOffset = item.SkinDrawCBOffset;
                    const glm::vec3 bmin = item.SkinnedMesh->GetBoundingMin();
                    const glm::vec3 bmax = item.SkinnedMesh->GetBoundingMax();
                    if (glm::any(glm::greaterThan(bmax, bmin))) {
                        const glm::vec3 localCenter = (bmin + bmax) * 0.5f;
                        const glm::vec3 localHalf = (bmax - bmin) * 0.5f;
                        draw.WorldBoundsCenter = glm::vec3(item.PushConsts.Model * glm::vec4(localCenter, 1.0f));
                        const glm::vec3 s(
                            glm::length(glm::vec3(item.PushConsts.Model[0])),
                            glm::length(glm::vec3(item.PushConsts.Model[1])),
                            glm::length(glm::vec3(item.PushConsts.Model[2])));
                        draw.WorldBoundsRadius = glm::length(localHalf * s);
                    }
                } else {
                    draw.Mesh = item.Mesh.get();
                    const uint32_t lodCount = item.Mesh->GetLODCount();
                    draw.LODIndex = (useCoarseLOD && lodCount > 1u) ? (lodCount - 1u) : item.LODIndex;
                    const glm::vec3 bmin = item.Mesh->GetBoundingMin();
                    const glm::vec3 bmax = item.Mesh->GetBoundingMax();
                    if (glm::any(glm::greaterThan(bmax, bmin))) {
                        const glm::vec3 localCenter = (bmin + bmax) * 0.5f;
                        const glm::vec3 localHalf = (bmax - bmin) * 0.5f;
                        draw.WorldBoundsCenter = glm::vec3(item.PushConsts.Model * glm::vec4(localCenter, 1.0f));
                        const glm::vec3 s(
                            glm::length(glm::vec3(item.PushConsts.Model[0])),
                            glm::length(glm::vec3(item.PushConsts.Model[1])),
                            glm::length(glm::vec3(item.PushConsts.Model[2])));
                        draw.WorldBoundsRadius = glm::length(localHalf * s);
                    }
                }
                std::memcpy(draw.PushConstants.data(), &item.PushConsts, sizeof(RHIObjectPushConstants));
                if (allowPreparedMaterial && !item.UseCustomShader && item.DrawResourceIndex < materialDraws.size()) {
                    const auto& res = *materialDraws[item.DrawResourceIndex];
                    draw.MaterialCBV = res.Constants.GetCBV();
                    draw.MaterialSet = res.Set;
                } else {
                    if (captureCustomDrawIdx == ddgiCaptureDraws.size()) {
                        auto res = std::make_unique<MaterialDrawResources>();
                        if (!res->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "DDGICaptureMaterial")) ||
                            !(res->Set = forwardPool.AllocateDescriptorSet(forwardLayout, 0))) {
                            if (outError) *outError = "DDGICapture material allocation failed";
                            return false;
                        }
                        ddgiCaptureDraws.push_back(std::move(res));
                    }
                    auto& capRes = *ddgiCaptureDraws[captureCustomDrawIdx++];
                    if (!PopulateBuiltinMaterialResource(item.Surface, capRes, false, ctx, nullptr, 0.0f, glm::vec4(0.0f), item.DecalReceiverMask, item.IsSkinned, item.LightChannelMask)) {
                        if (outError) *outError = "DDGICapture material binding preparation failed";
                        return false;
                    }
                    draw.MaterialCBV = capRes.Constants.GetCBV();
                    draw.MaterialSet = capRes.Set;
                }
                outDraws.push_back(draw);
            }
            return true;
        };
        return appendDraws(opaqueQueue, true) && appendDraws(culledOpaqueQueue, false);
    }

    bool SceneDrawListBuilder::RenderDrawItem(RHICommandBuffer& commands,
                                              const DrawItem& item,
                                              const ForwardDrawBindState& state,
                                              PassRecorder& recorder,
                                              uint32_t& ioDrawCallCount,
                                              uint32_t& ioRenderedEntityCount,
                                              uint64_t& ioStreamedTransformBytes) const {
        if (item.UseCustomShader) {
            const auto& generation = *item.CustomGeneration;
            const auto& customLayout = item.UseBindlessMaterialGraph
                ? generation.BindlessPipelineLayout
                : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
            const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
            const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
            for (size_t i = 0; i < resource.Sets.size(); ++i) {
                if (!recorder.BindDescriptor(static_cast<uint32_t>(i), resource.Sets[i], nri::BindPoint::GRAPHICS)) return false;
            }
            commands.SetPipeline(item.PreparedPipeline);
            if (item.IsSkinned) {
                item.SkinnedMesh->Bind(commands);
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                item.Mesh->Bind(commands);
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }

            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *state.ForwardPipelineLayout);
            state.ForwardDescriptorPool->Bind(commands.GetNative());
            commands.SetRootDescriptor(0, state.SceneCBV);
            commands.SetRootDescriptor(1, state.LightCBV);
            commands.SetRootDescriptor(3, state.CascadeShadowCBV);
            commands.SetRootDescriptor(4, state.LocalShadowCBV);
            commands.SetRootDescriptor(5, state.ReflectionProbeCBV);
            commands.SetRootDescriptor(6, state.ActiveForwardFogCBV);
            commands.SetRootDescriptor(7, state.ActiveForwardDDGICBV);
            if (state.DefaultInstanceCBV) {
                commands.SetRootDescriptor(8, state.DefaultInstanceCBV, 0);
            }
        } else {
            const auto& resource = *ActiveMaterialDraws()[item.DrawResourceIndex];
            commands.SetPipeline(item.PreparedPipeline);
            commands.SetRootDescriptor(2, resource.Constants.GetCBV());
            if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS)) ||
                (state.BindlessSpace9Set && !recorder.BindDescriptor(6, state.BindlessSpace9Set, nri::BindPoint::GRAPHICS))) {
                return false;
            }
            if (item.IsSkinned) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                commands.SetRootDescriptor(8, state.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
            } else if (state.DefaultInstanceCBV) {
                commands.SetRootDescriptor(8, state.DefaultInstanceCBV, 0);
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += sizeof(item.PushConsts);
            if (item.IsSkinned) {
                item.SkinnedMesh->Bind(commands);
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                item.Mesh->Bind(commands);
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
        }
        if (!commands.IsRecording()) return false;
        ++ioRenderedEntityCount;
        return true;
    }

    bool SceneDrawListBuilder::RenderOpaqueBatches(RHICommandBuffer& commands,
                                                   const SceneDrawList& list,
                                                   const ForwardDrawBindState& state,
                                                   PassRecorder& recorder,
                                                   uint32_t& ioDrawCallCount,
                                                   uint32_t& ioRenderedEntityCount,
                                                   uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, false, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderPreOpaqueBatches(RHICommandBuffer& commands,
                                                      const SceneDrawList& list,
                                                      const ForwardDrawBindState& state,
                                                      PassRecorder& recorder,
                                                      uint32_t& ioDrawCallCount,
                                                      uint32_t& ioRenderedEntityCount,
                                                      uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, true, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderDepthPrepassBatches(RHICommandBuffer& commands,
                                                         const SceneDrawList& list,
                                                         const ForwardDrawBindState& state,
                                                         PassRecorder& recorder,
                                                         uint32_t& ioDrawCallCount,
                                                         uint32_t& ioRenderedEntityCount,
                                                         uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, true, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderOpaqueBatchesInternal(RHICommandBuffer& commands,
                                                           const SceneDrawList& list,
                                                           const ForwardDrawBindState& state,
                                                           PassRecorder& recorder,
                                                           bool stage1PreOpaque,
                                                           uint32_t& ioDrawCallCount,
                                                           uint32_t& ioRenderedEntityCount,
                                                           uint64_t& ioStreamedTransformBytes) const {
        struct CustomForwardBindTracker : ForwardBindTracker {
            bool CustomPoolBound = false;
            std::array<nri::DescriptorSet*, 8> CustomSets{};
            uint32_t CustomSetCount = 0u;

            void ResetToForward(RHICommandBuffer& commands, const ForwardDrawBindState& state) {
                BindForwardLayoutAndGlobals(commands, state);
                CustomPoolBound = false;
                CustomSets.fill(nullptr);
                CustomSetCount = 0u;
            }
        } tracker;
        tracker.Layout = state.ForwardPipelineLayout;
        tracker.InstanceCBV = state.DefaultInstanceCBV;

        auto drawBuiltinItemOrBatch = [&](const DrawItem& item, uint32_t instanceCount, RHIBuffer* instanceCB) -> bool {
            if (tracker.Layout != state.ForwardPipelineLayout) {
                tracker.ResetToForward(commands, state);
            }
            if (!tracker.OcclusionAndFogBound) {
                if (!recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                    (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                    (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS)) ||
                    (state.BindlessSpace9Set && !recorder.BindDescriptor(6, state.BindlessSpace9Set, nri::BindPoint::GRAPHICS))) {
                    return false;
                }
                tracker.OcclusionAndFogBound = true;
            }
            if (item.IsSkinned && !tracker.SkinningSetBound) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                tracker.SkinningSetBound = true;
            }
            const uint32_t resourceIndex = (stage1PreOpaque && item.UseCustomShader)
                ? item.Stage1FallbackBuiltinResourceIndex
                : item.DrawResourceIndex;
            const auto& resource = *ActiveMaterialDraws()[resourceIndex];
            auto* const targetPipeline = stage1PreOpaque ? item.Stage1PreparedPipeline : item.PreparedPipeline;
            if (tracker.Pipeline != targetPipeline) {
                commands.SetPipeline(targetPipeline);
                tracker.Pipeline = targetPipeline;
            }
            if (tracker.MaterialCBV != resource.Constants.GetCBV()) {
                commands.SetRootDescriptor(2, resource.Constants.GetCBV());
                tracker.MaterialCBV = resource.Constants.GetCBV();
            }
            if (tracker.MaterialSet != resource.Set) {
                if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS)) return false;
                tracker.MaterialSet = resource.Set;
            }
            nri::Descriptor* desiredInstanceCBV = item.IsSkinned
                ? state.SkinDrawConstantsCBV
                : (instanceCB ? instanceCB->GetCBV() : state.DefaultInstanceCBV);
            const uint32_t desiredOffset = item.IsSkinned ? item.SkinDrawCBOffset : 0u;
            if ((tracker.InstanceCBV != desiredInstanceCBV || tracker.InstanceCBOffset != desiredOffset) && desiredInstanceCBV) {
                commands.SetRootDescriptor(8, desiredInstanceCBV, desiredOffset);
                tracker.InstanceCBV = desiredInstanceCBV;
                tracker.InstanceCBOffset = desiredOffset;
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += instanceCB
                ? (sizeof(item.PushConsts) + sizeof(RHIBatchInstanceConstants))
                : sizeof(item.PushConsts);
            if (item.IsSkinned) {
                if (tracker.SkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    tracker.SkinnedMesh = item.SkinnedMesh.get();
                    tracker.Mesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += 1u;
                ioRenderedEntityCount += 1u;
            } else {
                if (tracker.Mesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    tracker.Mesh = item.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, instanceCount);
                    if (!commands.IsRecording()) return false;
                    ioDrawCallCount += 1u;
                    ioRenderedEntityCount += instanceCount;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex, instanceCount);
                    if (!commands.IsRecording()) return false;
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                    ioRenderedEntityCount += instanceCount;
                }
            }
            return true;
        };

        auto drawCustomItem = [&](const DrawItem& item) -> bool {
            const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
            if (stage1PreOpaque) {
                if (resource.Stage1UsesFallback) {
                    return drawBuiltinItemOrBatch(item, 1u, nullptr);
                }
                if (!resource.Stage1Pipeline || !resource.Stage1Layout) {
                    return false;
                }
            }
            const auto& generation = *item.CustomGeneration;
            auto* const customLayout = stage1PreOpaque
                ? &(*resource.Stage1Layout)
                : (item.UseBindlessMaterialGraph
                    ? generation.BindlessPipelineLayout.get()
                    : (item.IsSkinned ? generation.SkinnedPipelineLayout.get() : generation.PipelineLayout.get()));
            const auto& sets = stage1PreOpaque ? resource.Stage1Sets : resource.Sets;
            auto* const customPipeline = stage1PreOpaque ? &(*resource.Stage1Pipeline) : item.PreparedPipeline;
            if (tracker.Layout != customLayout) {
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                tracker.Layout = customLayout;
                tracker.CustomSets.fill(nullptr);
                tracker.CustomSetCount = 0u;
                tracker.Pipeline = nullptr;
                tracker.MaterialCBV = nullptr;
                tracker.MaterialSet = nullptr;
                tracker.InstanceCBV = nullptr;
                tracker.InstanceCBOffset = 0;
                tracker.SkinningSetBound = false;
                tracker.OcclusionAndFogBound = false;
            }
            if (!tracker.CustomPoolBound) {
                const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
                tracker.CustomPoolBound = true;
            }
            const size_t setCount = sets.size();
            for (size_t i = 0; i < setCount; ++i) {
                if (i >= tracker.CustomSetCount || i >= tracker.CustomSets.size() || tracker.CustomSets[i] != sets[i]) {
                    if (!recorder.BindDescriptor(static_cast<uint32_t>(i), sets[i], nri::BindPoint::GRAPHICS)) return false;
                    if (i < tracker.CustomSets.size()) {
                        tracker.CustomSets[i] = sets[i];
                    }
                }
            }
            tracker.CustomSetCount = static_cast<uint32_t>(std::min(setCount, tracker.CustomSets.size()));
            if (tracker.Pipeline != customPipeline) {
                commands.SetPipeline(customPipeline);
                tracker.Pipeline = customPipeline;
            }
            const bool bindlessDraw = stage1PreOpaque ? resource.Stage1UsesBindless : item.UseBindlessMaterialGraph;
            if (bindlessDraw) {
                CustomDrawResources::BindlessGraphPushConstants pushData{};
                pushData.DrawMeta = glm::uvec4(item.BindlessInstanceRecordByteOffset, 0u, 0u, 0u);
                commands.SetRootConstants(0u, &pushData, sizeof(pushData));
                ioStreamedTransformBytes += sizeof(pushData);
            }
            if (item.IsSkinned) {
                if (tracker.SkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    tracker.SkinnedMesh = item.SkinnedMesh.get();
                    tracker.Mesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                if (tracker.Mesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    tracker.Mesh = item.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
            if (!commands.IsRecording()) return false;
            ++ioRenderedEntityCount;
            return true;
        };

        auto canDrawBindlessCustomBatch = [&](const OpaqueBatch& batch) -> bool {
            if (batch.BindlessMode == BindlessCustomBatchMode::None || batch.Count <= 1u) return false;
            const auto& first = list.OpaqueQueue[batch.StartIndex];
            if (!first.UseCustomShader || !first.UseBindlessMaterialGraph || !first.CustomGeneration) return false;
            const auto& resource = *ActiveCustomDraws()[first.DrawResourceIndex];
            if (stage1PreOpaque && (resource.Stage1UsesFallback || !resource.Stage1UsesBindless ||
                                    !resource.Stage1Pipeline || !resource.Stage1Layout)) {
                return false;
            }
            if (batch.BindlessMode == BindlessCustomBatchMode::IndirectArena) {
                nri::Pipeline* indirectPipe = stage1PreOpaque ? batch.Stage1IndirectPipeline : batch.IndirectPipeline;
                if (!indirectPipe || !batch.IndirectArgBuffer || !batch.InstanceSlotBuffer || !batch.GeometryArena) {
                    return false;
                }
            }
            return true;
        };

        auto drawBindlessCustomBatch = [&](const OpaqueBatch& batch) -> bool {
            const auto& first = list.OpaqueQueue[batch.StartIndex];
            const auto& resource = *ActiveCustomDraws()[first.DrawResourceIndex];
            const auto& generation = *first.CustomGeneration;
            auto* const customLayout = stage1PreOpaque
                ? &(*resource.Stage1Layout)
                : generation.BindlessPipelineLayout.get();
            const auto& sets = stage1PreOpaque ? resource.Stage1Sets : resource.Sets;
            auto* const customPipeline = (batch.BindlessMode == BindlessCustomBatchMode::IndirectArena)
                ? (stage1PreOpaque ? batch.Stage1IndirectPipeline : batch.IndirectPipeline)
                : (stage1PreOpaque ? &(*resource.Stage1Pipeline) : first.PreparedPipeline);
            if (!customLayout || !customPipeline) return false;
            if (tracker.Layout != customLayout) {
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                tracker.Layout = customLayout;
                tracker.CustomSets.fill(nullptr);
                tracker.CustomSetCount = 0u;
                tracker.Pipeline = nullptr;
                tracker.MaterialCBV = nullptr;
                tracker.MaterialSet = nullptr;
                tracker.InstanceCBV = nullptr;
                tracker.InstanceCBOffset = 0;
                tracker.SkinningSetBound = false;
                tracker.OcclusionAndFogBound = false;
            }
            if (!tracker.CustomPoolBound) {
                const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
                tracker.CustomPoolBound = true;
            }
            const size_t setCount = sets.size();
            for (size_t i = 0; i < setCount; ++i) {
                if (i >= tracker.CustomSetCount || i >= tracker.CustomSets.size() || tracker.CustomSets[i] != sets[i]) {
                    if (!recorder.BindDescriptor(static_cast<uint32_t>(i), sets[i], nri::BindPoint::GRAPHICS)) return false;
                    if (i < tracker.CustomSets.size()) {
                        tracker.CustomSets[i] = sets[i];
                    }
                }
            }
            tracker.CustomSetCount = static_cast<uint32_t>(std::min(setCount, tracker.CustomSets.size()));
            if (tracker.Pipeline != customPipeline) {
                commands.SetPipeline(customPipeline);
                tracker.Pipeline = customPipeline;
            }
            CustomDrawResources::BindlessGraphPushConstants pushData{};
            pushData.DrawMeta = glm::uvec4(batch.BindlessInstanceTableByteOffset, 0u, 0u, 0u);
            commands.SetRootConstants(0u, &pushData, sizeof(pushData));
            ioStreamedTransformBytes += sizeof(pushData);
            if (batch.BindlessMode == BindlessCustomBatchMode::InstancedSameMesh) {
                if (tracker.Mesh != first.Mesh.get()) {
                    first.Mesh->Bind(commands);
                    tracker.Mesh = first.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                if (!first.Mesh->GetSubmeshes().empty() && first.SubmeshIndex < first.Mesh->GetSubmeshes().size() &&
                    (first.SubmeshIndex > 0u || first.Mesh->GetSubmeshCount() > 1u)) {
                    first.Mesh->DrawSubmesh(commands, first.SubmeshIndex, batch.Count);
                    ioDrawCallCount += 1u;
                } else {
                    first.Mesh->DrawLOD(commands, first.LODIndex, batch.Count);
                    ioDrawCallCount += static_cast<uint32_t>(first.Mesh->GetSubmeshCount());
                }
            } else {
                if (!batch.GeometryArena->BindVertexAndIndexBuffers(commands)) return false;
                commands.SetVertexBuffer(1u, batch.InstanceSlotBuffer->GetNative(), 0ull, sizeof(uint32_t));
                if (!commands.KeepAlive(batch.InstanceSlotBuffer->AcquireLease()) ||
                    !commands.KeepAlive(batch.IndirectArgBuffer->AcquireLease())) {
                    return false;
                }
                if (!commands.RecordDrawIndexedIndirect(*batch.IndirectArgBuffer, 0ull, batch.Count)) {
                    return false;
                }
                tracker.Mesh = nullptr;
                tracker.SkinnedMesh = nullptr;
                ioDrawCallCount += 1u;
            }
            if (!commands.IsRecording()) return false;
            ioRenderedEntityCount += batch.Count;
            return true;
        };

        if (!list.OpaqueBatches.empty()) {
            for (const auto& batch : list.OpaqueBatches) {
                if (batch.Count == 0) continue;
                uint32_t unhandledCount = 0u;
                for (uint32_t offset = 0u; offset < batch.Count; ++offset) {
                    const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                    if (!ShouldSkipOpaqueItem(item, stage1PreOpaque)) {
                        ++unhandledCount;
                    }
                }
                if (unhandledCount == 0u) continue;
                const auto& first = list.OpaqueQueue[batch.StartIndex];
                if (first.UseCustomShader) {
                    if (unhandledCount == batch.Count && canDrawBindlessCustomBatch(batch)) {
                        if (!drawBindlessCustomBatch(batch)) return false;
                        continue;
                    }
                    for (uint32_t offset = 0; offset < batch.Count; ++offset) {
                        const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                        if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                        if (!drawCustomItem(item)) return false;
                    }
                    continue;
                }
                if (unhandledCount == batch.Count) {
                    if (!drawBuiltinItemOrBatch(first, batch.Count, batch.InstanceCB)) return false;
                } else {
                    for (uint32_t offset = 0; offset < batch.Count; ++offset) {
                        const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                        if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                        if (!drawBuiltinItemOrBatch(item, 1u, nullptr)) return false;
                    }
                }
            }
        } else {
            for (const auto& item : list.OpaqueQueue) {
                if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                if (item.UseCustomShader) {
                    if (!drawCustomItem(item)) return false;
                } else {
                    if (!drawBuiltinItemOrBatch(item, 1u, nullptr)) return false;
                }
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::RenderTransparentQueue(RHICommandBuffer& commands,
                                                      const SceneDrawList& list,
                                                      const ForwardDrawBindState& state,
                                                      PassRecorder& recorder,
                                                      uint32_t& ioDrawCallCount,
                                                      uint32_t& ioRenderedEntityCount,
                                                      uint64_t& ioStreamedTransformBytes) const {
        ForwardBindTracker tracker;
        tracker.Layout = state.ForwardPipelineLayout;
        tracker.InstanceCBV = state.DefaultInstanceCBV;

        for (const auto& item : list.TransparentQueue) {
            if (item.UseCustomShader) {
                const auto& generation = *item.CustomGeneration;
                const auto& customLayout = item.UseBindlessMaterialGraph
                    ? generation.BindlessPipelineLayout
                    : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
                for (size_t i = 0; i < resource.Sets.size(); ++i) {
                    if (!recorder.BindDescriptor(static_cast<uint32_t>(i), resource.Sets[i], nri::BindPoint::GRAPHICS)) return false;
                }
                commands.SetPipeline(item.PreparedPipeline);
                if (item.UseBindlessMaterialGraph) {
                    CustomDrawResources::BindlessGraphPushConstants pushData{};
                    pushData.DrawMeta = glm::uvec4(item.BindlessInstanceRecordByteOffset, 0u, 0u, 0u);
                    commands.SetRootConstants(0u, &pushData, sizeof(pushData));
                    ioStreamedTransformBytes += sizeof(pushData);
                }
                if (item.IsSkinned) {
                    item.SkinnedMesh->Bind(commands);
                    item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->Bind(commands);
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
                if (!commands.IsRecording()) return false;
                ++ioRenderedEntityCount;
                tracker.Layout = customLayout.get();
                tracker.Pipeline = nullptr;
                tracker.MaterialCBV = nullptr;
                tracker.MaterialSet = nullptr;
                tracker.InstanceCBV = nullptr;
                tracker.InstanceCBOffset = 0;
                tracker.SkinningSetBound = false;
                tracker.Mesh = nullptr;
                tracker.SkinnedMesh = nullptr;
                tracker.OcclusionAndFogBound = false;
                continue;
            }
            if (tracker.Layout != state.ForwardPipelineLayout) {
                tracker.BindForwardLayoutAndGlobals(commands, state);
            }
            if (!tracker.OcclusionAndFogBound) {
                if (!recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                    (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                    (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS)) ||
                    (state.BindlessSpace9Set && !recorder.BindDescriptor(6, state.BindlessSpace9Set, nri::BindPoint::GRAPHICS))) {
                    return false;
                }
                tracker.OcclusionAndFogBound = true;
            }
            if (item.IsSkinned && !tracker.SkinningSetBound) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                tracker.SkinningSetBound = true;
            }
            const auto& resource = *ActiveMaterialDraws()[item.DrawResourceIndex];
            if (tracker.Pipeline != item.PreparedPipeline) {
                commands.SetPipeline(item.PreparedPipeline);
                tracker.Pipeline = item.PreparedPipeline;
            }
            if (tracker.MaterialCBV != resource.Constants.GetCBV()) {
                commands.SetRootDescriptor(2, resource.Constants.GetCBV());
                tracker.MaterialCBV = resource.Constants.GetCBV();
            }
            if (tracker.MaterialSet != resource.Set) {
                if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS)) return false;
                tracker.MaterialSet = resource.Set;
            }
            nri::Descriptor* desiredInstanceCBV = item.IsSkinned ? state.SkinDrawConstantsCBV : state.DefaultInstanceCBV;
            const uint32_t desiredOffset = item.IsSkinned ? item.SkinDrawCBOffset : 0u;
            if ((tracker.InstanceCBV != desiredInstanceCBV || tracker.InstanceCBOffset != desiredOffset) && desiredInstanceCBV) {
                commands.SetRootDescriptor(8, desiredInstanceCBV, desiredOffset);
                tracker.InstanceCBV = desiredInstanceCBV;
                tracker.InstanceCBOffset = desiredOffset;
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += sizeof(item.PushConsts);
            if (item.IsSkinned) {
                if (tracker.SkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    tracker.SkinnedMesh = item.SkinnedMesh.get();
                    tracker.Mesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += 1u;
            } else {
                if (tracker.Mesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    tracker.Mesh = item.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                item.Mesh->DrawLOD(commands, item.LODIndex);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
            }
            ++ioRenderedEntityCount;
        }
        return true;
    }

    bool SceneDrawListBuilder::UpdateAllMaterialTextures(RHIDescriptorPool& forwardPool,
                                                         nri::DescriptorSet* defaultSet,
                                                         uint32_t rangeIndex,
                                                         uint32_t baseSlot,
                                                         std::span<nri::Descriptor* const> descriptors) const {
        if (defaultSet && !forwardPool.UpdateTextureRange(defaultSet, rangeIndex, baseSlot, descriptors)) return false;
        for (const auto& draw : ActiveMaterialDraws()) {
            if (!forwardPool.UpdateTextureRange(draw->Set, rangeIndex, baseSlot, descriptors)) return false;
        }
        return true;
    }

    bool SceneDrawListBuilder::UpdateAllMaterialTexture(RHIDescriptorPool& forwardPool,
                                                        nri::DescriptorSet* defaultSet,
                                                        uint32_t rangeIndex,
                                                        uint32_t slot,
                                                        nri::Descriptor* srv) const {
        if (defaultSet && !forwardPool.UpdateTexture(defaultSet, rangeIndex, slot, srv)) return false;
        for (const auto& draw : ActiveMaterialDraws()) {
            if (!forwardPool.UpdateTexture(draw->Set, rangeIndex, slot, srv)) return false;
        }
        return true;
    }

    void SceneDrawListBuilder::ObserveMaterialGeneration(const SceneDrawList& list,
                                                         bool includeTransparent,
                                                         ViewContext& viewCtx,
                                                         bool useTAA,
                                                         float jitterX,
                                                         float jitterY,
                                                         TemporalHistorySelection& ioTemporalSelection) {
        std::vector<std::pair<uint32_t, uint64_t>> identities;
        auto collect = [&](const std::vector<DrawItem>& queue) {
            for (const auto& item : queue) {
                const auto entity = static_cast<uint32_t>(item.DiagnosticEntity);
                identities.emplace_back(entity, item.Surface.Generation);
                viewCtx.Diagnostics().AddMaterial(entity, item.Surface);
                if (item.Surface.Fallback) {
                    viewCtx.Diagnostics().AddFallback(item.Surface.Diagnostic);
                    m_MaterialDiagnostics[entity] = item.Surface.Diagnostic;
                }
            }
        };
        collect(list.OpaqueQueue);
        if (includeTransparent) collect(list.TransparentQueue);
        for (const auto& culled : list.CulledMaterialRecords) {
            if (culled.Transparent && !includeTransparent) continue;
            const auto entity = static_cast<uint32_t>(culled.DiagnosticEntity);
            identities.emplace_back(entity, culled.Surface.Generation);
            viewCtx.Diagnostics().AddMaterial(entity, culled.Surface);
            if (culled.Surface.Fallback) {
                viewCtx.Diagnostics().AddFallback(culled.Surface.Diagnostic);
                m_MaterialDiagnostics[entity] = culled.Surface.Diagnostic;
            }
        }
        std::sort(identities.begin(), identities.end());
        uint64_t materialGeneration = 1469598103934665603ull;
        for (const auto& [entity, generation] : identities) {
            materialGeneration ^= entity;
            materialGeneration *= 1099511628211ull;
            materialGeneration ^= generation;
            materialGeneration *= 1099511628211ull;
        }
        if (viewCtx.ObserveMaterialGeneration(materialGeneration)) {
            ioTemporalSelection = viewCtx.Temporal().Begin(useTAA ? 2 : 0, { jitterX, jitterY });
        }
    }

    void SceneDrawListBuilder::PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const {
        if (!scene.CanMutate()) return;
        auto& registry = scene.GetRegistry();
        for (const auto& [id, diagnostic] : m_MaterialDiagnostics) {
            const auto found = world.FindStableUUID(id);
            const auto entity = static_cast<entt::entity>(id);
            if (!found || !registry.valid(entity) || !registry.all_of<IDComponent>(entity) ||
                registry.get<IDComponent>(entity).ID != *found) {
                continue;
            }
            if (auto* material = registry.try_get<MaterialComponent>(entity)) {
                material->CustomShaderDiagnostic = diagnostic;
                material->CustomShaderGeneration = 0;
                if (material->MaterialAsset) material->MaterialAsset->SetCustomShaderDiagnostic(diagnostic);
                if (const auto feedback = m_MaterialFeedback.find(id); feedback != m_MaterialFeedback.end()) {
                    if (!material->UseMaterialGraph) {
                        material->CustomProperties = feedback->second.Properties;
                    }
                    material->CustomShaderGeneration = feedback->second.Generation;
                    if (material->MaterialAsset) material->MaterialAsset->SetCustomProperties(feedback->second.Properties);
                }
            }
        }
    }

    nri::DescriptorSet* SceneDrawListBuilder::GetMaterialSet(const DrawItem& item) const {
        const auto& materialDraws = ActiveMaterialDraws();
        if (!item.UseCustomShader && item.DrawResourceIndex < materialDraws.size()) {
            return materialDraws[item.DrawResourceIndex]->Set;
        }
        return nullptr;
    }

} // namespace Kite::Passes
