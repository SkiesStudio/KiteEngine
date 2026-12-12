#include "ForwardOpaquePassInternal.hpp"
#include <Kite/ViewRequest.hpp>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner) {
            return RenderPassResult::Failed("CameraIndirectCull: uninitialized owner");
        }
        if (m_Owner->m_CameraIndirectPreparedThisFrame) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            m_Owner->m_CameraIndirectPreparedThisFrame = false;
        }
        m_Owner->m_IndirectBuckets.clear();
        m_Owner->m_CameraIndirectCandidateCount = 0u;
        m_Owner->m_CameraIndirectActive = false;

        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("CameraIndirectCull: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("CameraIndirectCull: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("CameraIndirectCull: native RHI unavailable");
        }
        const auto& f = *m_Owner->m_Frame;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return { RenderPassStatus::Disabled, "CameraIndirectCull: disabled" };
        }
        return {};
    }

    void ForwardOpaquePass::CameraIndirectCullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value()) return;
        const auto& f = *m_Owner->m_Frame;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return;
        }
        graph.AddPass("CameraIndirectCull", {});
    }

    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("CameraIndirectCull: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return {};
        }
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "CameraIndirectCull: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.GeometryArena || !fs.GeometryArena->IsValid() || !fs.InstanceStream ||
            !fs.InstanceSlice.Valid || !fs.InstanceSlice.Buffer || fs.InstanceSlice.InstanceCount == 0u ||
            !m_Owner->m_DrawListBuilder) {
            return {};
        }
        if (!m_Owner->m_InFrame && !m_Owner->EnsureActiveSlotReady(false)) {
            return RenderPassResult::Failed("CameraIndirectCull: failed to acquire idle descriptor slot");
        }
        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (!activeSlot.IndirectSpace8Set) {
            return {};
        }

        // Skip transitioning temporal-dither meshes so incoming/outgoing companion draws stay atomic.
        std::vector<uint8_t> skipWorldMesh(fs.InstanceSlice.WorldMeshToInstanceIndex.size(), 0u);
        for (const auto& item : fs.DrawList.OpaqueQueue) {
            if (item.WorldMeshIndex < skipWorldMesh.size() && std::abs(item.LODDitherParams.x) > 0.5f) {
                skipWorldMesh[item.WorldMeshIndex] = 1u;
            }
        }

        struct IndirectMaterialCompatKey {
            SurfaceType Surface = SurfaceType::Opaque;
            CullMode Cull = CullMode::None;
            bool DepthWrite = true;
            float SubsurfaceObjectKey = 0.0f;
            glm::vec4 UV{ 1.0f, 1.0f, 0.0f, 0.0f };
            glm::vec4 MaterialSurface{ 1.0f };
            glm::vec4 CoatAnisotropy{ 0.0f };
            glm::uvec4 Flags{ 0u };
            glm::vec4 DetailUV{ 1.0f, 1.0f, 0.0f, 0.0f };
            glm::vec4 DetailParameters{ 0.0f };
            glm::vec4 Refraction{ 0.0f };
            glm::vec3 RefractionTint{ 1.0f };
            uint32_t PackedFidelityParams = 0u;
            glm::vec4 Sheen{ 0.0f };
            glm::vec4 Subsurface{ 0.0f };
            glm::vec4 Absorption{ 0.0f };
            std::array<uint64_t, static_cast<size_t>(RHITextureSlot::Count)> TextureHandles{};
            std::array<std::string, static_cast<size_t>(RHITextureSlot::Count)> TexturePaths{};

            bool Matches(const IndirectMaterialCompatKey& o) const {
                if (Surface != o.Surface || Cull != o.Cull || DepthWrite != o.DepthWrite) return false;
                if (std::memcmp(&SubsurfaceObjectKey, &o.SubsurfaceObjectKey, sizeof(float)) != 0) return false;
                if (Flags != o.Flags) return false;
                if (PackedFidelityParams != o.PackedFidelityParams) return false;
                if (std::memcmp(&UV, &o.UV, sizeof(UV)) != 0 ||
                    std::memcmp(&MaterialSurface, &o.MaterialSurface, sizeof(MaterialSurface)) != 0 ||
                    std::memcmp(&CoatAnisotropy, &o.CoatAnisotropy, sizeof(CoatAnisotropy)) != 0 ||
                    std::memcmp(&DetailUV, &o.DetailUV, sizeof(DetailUV)) != 0 ||
                    std::memcmp(&DetailParameters, &o.DetailParameters, sizeof(DetailParameters)) != 0 ||
                    std::memcmp(&Refraction, &o.Refraction, sizeof(Refraction)) != 0 ||
                    std::memcmp(&RefractionTint, &o.RefractionTint, sizeof(RefractionTint)) != 0 ||
                    std::memcmp(&Sheen, &o.Sheen, sizeof(Sheen)) != 0 ||
                    std::memcmp(&Subsurface, &o.Subsurface, sizeof(Subsurface)) != 0 ||
                    std::memcmp(&Absorption, &o.Absorption, sizeof(Absorption)) != 0) {
                    return false;
                }
                for (size_t s = 0; s < TextureHandles.size(); ++s) {
                    if ((Flags.x & (1u << s)) != 0u) {
                        if (TextureHandles[s] != o.TextureHandles[s] || TexturePaths[s] != o.TexturePaths[s]) {
                            return false;
                        }
                    }
                }
                return true;
            }
        };

        auto makeCompatKeyFromSurface = [](const ResolvedSurface& surf,
                                           const RHIObjectPushConstants& pushConsts) -> IndirectMaterialCompatKey {
            const RHIMaterialConstants mc = surf.ToMaterialConstants();
            IndirectMaterialCompatKey k{};
            k.Surface = surf.Surface;
            k.Cull = surf.Cull;
            k.DepthWrite = surf.DepthWrite;
            k.SubsurfaceObjectKey = 0.0f;
            k.UV = mc.UVTransform;
            k.MaterialSurface = mc.Surface;
            k.CoatAnisotropy = mc.CoatAnisotropy;
            k.Flags = mc.Flags;
            k.Flags.x = surf.TextureFlags;
            k.DetailUV = mc.DetailUVTransform;
            k.DetailParameters = mc.DetailParameters;
            k.Refraction = mc.Refraction;
            k.RefractionTint = mc.RefractionTint;
            k.PackedFidelityParams = mc.PackedFidelityParams;
            k.Sheen = mc.Sheen;
            k.Subsurface = mc.Subsurface;
            k.Absorption = mc.Absorption;
            (void)pushConsts;
            for (size_t s = 0; s < k.TextureHandles.size(); ++s) {
                if ((k.Flags.x & (1u << s)) != 0u) {
                    const auto& binding = surf.Textures[s];
                    if (binding.Native) {
                        const auto h = binding.Native->GetHandle();
                        k.TextureHandles[s] = (static_cast<uint64_t>(h.Slot) << 32) | h.Generation;
                    }
                    k.TexturePaths[s] = binding.Path;
                }
            }
            return k;
        };

        auto makeCompatKey = [&](const DrawItem& item) -> IndirectMaterialCompatKey {
            IndirectMaterialCompatKey k = makeCompatKeyFromSurface(item.Surface, item.PushConsts);
            k.Surface = item.SurfaceType;
            k.Cull = item.CullMode;
            k.DepthWrite = item.DepthWrite;
            k.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
            return k;
        };

        struct BucketGroup {
            SurfaceType Surface = SurfaceType::Opaque;
            CullMode Cull = CullMode::None;
            bool DepthWrite = true;
            uint32_t DrawResourceIndex = 0u;
            IndirectMaterialCompatKey CompatKey{};
            RHIObjectPushConstants PushConsts{};
            std::vector<size_t> QueueIndices;
            std::vector<std::pair<uint32_t, uint32_t>> FoliageRanges;
            uint32_t FoliageInstanceCount = 0u;
            uint32_t MinInst = UINT32_MAX;
            uint32_t MaxInst = 0u;
        };
        std::vector<BucketGroup> groups;
        std::vector<uint8_t> claimedInstances(fs.InstanceSlice.InstanceCount, 0u);
        std::vector<ForwardIndirectInstanceMaterial> indirectMaterials(fs.InstanceSlice.InstanceCount);
        constexpr size_t kMaxBuckets = 64u;
        constexpr uint32_t kMaxIndirectDraws = 16384u;
        constexpr uint32_t kMaxFoliageCandidatesPerView = 65536u;
        uint32_t totalEligible = 0u;
        uint32_t totalFoliageEligible = 0u;
        const size_t matCount = m_Owner->m_DrawListBuilder->GetMaterialDrawCount();

        if (!f.CameraIndirectFoliageOnly) {
            for (size_t qi = 0u; qi < fs.DrawList.OpaqueQueue.size() && totalEligible < kMaxIndirectDraws; ++qi) {
                const auto& item = fs.DrawList.OpaqueQueue[qi];
                if (item.IsSkinned || item.UseCustomShader || item.HandledByVisibilityBuffer) continue;
                if (item.Surface.EnablePOMPixelDepthOffset) continue;
                if (item.SurfaceType != SurfaceType::Opaque && item.SurfaceType != SurfaceType::Cutout) continue;
                if (item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshToInstanceIndex.size() ||
                    item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshArenaHandles.size() ||
                    skipWorldMesh[item.WorldMeshIndex] != 0u) {
                    continue;
                }
                const uint32_t instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
                if (instIdx == UINT32_MAX || instIdx >= fs.InstanceSlice.InstanceCount || claimedInstances[instIdx] != 0u) {
                    continue;
                }
                if (!fs.InstanceSlice.WorldMeshArenaHandles[item.WorldMeshIndex].Valid) continue;
                if (item.DrawResourceIndex >= matCount || !m_Owner->m_DrawListBuilder->GetMaterialDraw(item.DrawResourceIndex)) continue;

                // Per-instance ColorPrimary/Secondary/Params/MaterialExtra travel via t1/space8
                // so instances sharing fixed-slot b3/space1 material bindings merge into one indirect draw.
                IndirectMaterialCompatKey itemKey = makeCompatKey(item);
                size_t foundGroup = groups.size();
                for (size_t gi = 0u; gi < groups.size(); ++gi) {
                    if (groups[gi].CompatKey.Matches(itemKey)) {
                        foundGroup = gi;
                        break;
                    }
                }
                if (foundGroup == groups.size()) {
                    if (groups.size() >= kMaxBuckets) continue;
                    BucketGroup ng{};
                    ng.Surface = item.SurfaceType;
                    ng.Cull = item.CullMode;
                    ng.DepthWrite = item.DepthWrite;
                    ng.DrawResourceIndex = item.DrawResourceIndex;
                    ng.CompatKey = std::move(itemKey);
                    ng.PushConsts = item.PushConsts;
                    groups.push_back(std::move(ng));
                }
                auto& g = groups[foundGroup];
                g.QueueIndices.push_back(qi);
                g.MinInst = std::min(g.MinInst, instIdx);
                g.MaxInst = std::max(g.MaxInst, instIdx);
                claimedInstances[instIdx] = 1u;
                indirectMaterials[instIdx] = {
                    item.PushConsts.ColorPrimary,
                    item.PushConsts.ColorSecondary,
                    item.PushConsts.Params,
                    item.PushConsts.MaterialExtra
                };
                ++totalEligible;
            }
        }

        // M45-C1.2: Wire resolved world.InstancedBatches into Forward+ GPU indirect buckets
        if (!fs.World->InstancedBatches.empty() && !fs.InstanceSlice.WorldInstancedBatchRanges.empty()) {
            const auto prepareCtx = fs.BuildDrawPrepareContext();
            const auto& instRanges = fs.InstanceSlice.WorldInstancedBatchRanges;
            for (size_t bi = 0u; bi < fs.World->InstancedBatches.size() && bi < instRanges.size(); ++bi) {
                if (bi < fs.HandledInstancedBatches.size() && fs.HandledInstancedBatches[bi] != 0u) {
                    continue;
                }
                const auto& batch = fs.World->InstancedBatches[bi];
                const auto& range = instRanges[bi];
                if (!batch.Visible || range.InstanceCount == 0u || !range.ArenaHandle.Valid ||
                    range.FirstInstance + range.InstanceCount > fs.InstanceSlice.InstanceCount) {
                    continue;
                }
                ResolvedSurface folSurf{};
                RHIObjectPushConstants folPush{};
                uint32_t folDrawIdx = 0u;
                std::string prepErr;
                if (!m_Owner->m_DrawListBuilder->PrepareExternalBuiltinMaterial(
                        *context.Graph, batch.Material, prepareCtx, folDrawIdx, folSurf, folPush, &prepErr)) {
                    continue;
                }
                if (folSurf.Surface != SurfaceType::Opaque && folSurf.Surface != SurfaceType::Cutout) {
                    continue;
                }
                if (folSurf.EnablePOMPixelDepthOffset) {
                    continue;
                }
                const IndirectMaterialCompatKey batchKey = makeCompatKeyFromSurface(folSurf, folPush);
                const ForwardIndirectInstanceMaterial packedMat{
                    folPush.ColorPrimary, folPush.ColorSecondary, folPush.Params, folPush.MaterialExtra
                };

                uint32_t offset = 0u;
                while (offset < range.InstanceCount) {
                    const uint32_t sliceCount = std::min(kMaxFoliageCandidatesPerView, range.InstanceCount - offset);
                    const uint32_t sliceFirst = range.FirstInstance + offset;
                    const uint32_t sliceLast = sliceFirst + sliceCount - 1u;
                    offset += sliceCount;

                    size_t targetGroup = groups.size();
                    for (size_t gi = 0u; gi < groups.size(); ++gi) {
                        if (groups[gi].CompatKey.Matches(batchKey)) {
                            const uint32_t nextMin = std::min(groups[gi].MinInst, sliceFirst);
                            const uint32_t nextMax = std::max(groups[gi].MaxInst, sliceLast);
                            if (nextMax - nextMin + 1u <= kMaxFoliageCandidatesPerView) {
                                targetGroup = gi;
                                break;
                            }
                        }
                    }
                    if (targetGroup == groups.size()) {
                        if (groups.size() >= kMaxBuckets) break;
                        BucketGroup ng{};
                        ng.Surface = folSurf.Surface;
                        ng.Cull = folSurf.Cull;
                        ng.DepthWrite = folSurf.DepthWrite;
                        ng.DrawResourceIndex = folDrawIdx;
                        ng.CompatKey = batchKey;
                        ng.PushConsts = folPush;
                        groups.push_back(std::move(ng));
                    }
                    auto& g = groups[targetGroup];
                    g.FoliageRanges.emplace_back(sliceFirst, sliceCount);
                    g.FoliageInstanceCount += sliceCount;
                    g.MinInst = std::min(g.MinInst, sliceFirst);
                    g.MaxInst = std::max(g.MaxInst, sliceLast);
                    for (uint32_t ii = 0u; ii < sliceCount; ++ii) {
                        const uint32_t idx = sliceFirst + ii;
                        claimedInstances[idx] = 1u;
                        indirectMaterials[idx] = packedMat;
                    }
                    totalFoliageEligible += sliceCount;
                }
            }
        }
        if (groups.empty()) {
            return {};
        }

        const bool reflectionMRT = f.UseSSR || f.UsePlanarResolve;
        const bool sssMRT = f.UseSSS;
        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const LODSelectionPolicy lodPolicy = LODSelectionPolicy::FromSettings(*context.Settings);
        const glm::mat4& viewMat = context.Camera->GetViewMatrix();
        const glm::mat4& projZO = context.Camera->GetProjectionMatrixZO();
        const float nearClip = context.Camera->GetNearClip();

        std::vector<uint32_t> instanceTags(fs.InstanceSlice.InstanceCount, 0u);
        std::vector<GPUCullViewDesc> cullViews;
        std::vector<IndirectDrawBucket> preparedBuckets;
        std::vector<size_t> markedQueueIndices;
        cullViews.reserve(groups.size());
        preparedBuckets.reserve(groups.size());
        markedQueueIndices.reserve(totalEligible);

        uint32_t argCursor = 0u;
        uint32_t decCursor = 0u;
        for (size_t gi = 0u; gi < groups.size(); ++gi) {
            const auto& g = groups[gi];
            if (g.QueueIndices.empty() && g.FoliageInstanceCount == 0u) continue;
            const bool useStage1Bucket = fs.UseDecals && g.DepthWrite;
            const bool useDepthPrepassBucket = !fs.UseDecals && fs.UseForwardDepthPrepass && g.DepthWrite;
            const bool prepassEqual = useStage1Bucket || useDepthPrepassBucket;
            nri::Pipeline* pipe = m_Owner->CreateGraphicsPipelineInternal(
                f.SceneTargetFormat, f.DepthFormat, f.SampleCount,
                g.Surface, g.Cull, prepassEqual ? false : g.DepthWrite,
                reflectionMRT, fs.ReverseWinding, sssMRT, false, true, prepassEqual);
            nri::Pipeline* stage1Pipe = useStage1Bucket
                ? m_Owner->GetOrCreateStage1Pipeline(
                      f.DepthFormat, f.SampleCount, g.Cull, fs.ReverseWinding, false, true)
                : nullptr;
            nri::Pipeline* depthOnlyPipe = useDepthPrepassBucket
                ? m_Owner->GetOrCreateDepthOnlyPipeline(
                      f.DepthFormat, f.SampleCount, g.Cull, fs.ReverseWinding, false, true)
                : nullptr;
            const auto* matRes = m_Owner->m_DrawListBuilder->GetMaterialDraw(g.DrawResourceIndex);
            if (!pipe || (useStage1Bucket && !stage1Pipe) || (useDepthPrepassBucket && !depthOnlyPipe) ||
                !matRes || !matRes->Constants.IsValid() || !matRes->Set) {
                continue;
            }
            const uint32_t tag = static_cast<uint32_t>(gi + 1u);
            for (const size_t qi : g.QueueIndices) {
                const auto& item = fs.DrawList.OpaqueQueue[qi];
                const uint32_t instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
                instanceTags[instIdx] = tag;
                markedQueueIndices.push_back(qi);
            }
            for (const auto& [rFirst, rCount] : g.FoliageRanges) {
                for (uint32_t ii = 0u; ii < rCount; ++ii) {
                    instanceTags[rFirst + ii] = tag;
                }
            }
            const uint32_t candBase = g.MinInst;
            const uint32_t candCount = g.MaxInst - g.MinInst + 1u;
            const uint32_t argCap = static_cast<uint32_t>(g.QueueIndices.size() + g.FoliageInstanceCount);
            const uint32_t slotId = static_cast<uint32_t>(cullViews.size());
            GPUCullViewDesc cv = GPUIndirectCuller::BuildCameraCullView(
                viewMat, projZO, nearClip,
                std::max(1u, vpRect.Width), std::max(1u, vpRect.Height),
                lodPolicy,
                candBase, candCount,
                argCursor, argCap,
                argCursor, slotId, slotId, decCursor,
                kGPUPipelineBucketWildcard,
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                kGPUInstanceFlagIsSkinned,
                kGPUCullModeEnableFrustum | kGPUCullModeEnableGPUDiscreteLOD);
            cv.Reserved0.x = tag;
            if (context.Settings->EnableSmallFeatureInstanceCull)
                cv.CullPolicy.y = context.Settings->DefaultMinScreenSizePx;
            if (fs.ViewOverrides) {
                cv.CullPolicy.z *= fs.ViewOverrides->MeshCulling.Distance;
                cv.CullPolicy.w *= fs.ViewOverrides->MeshCulling.ScreenSize;
            }
            if (fs.CaptureActive || fs.PlanarActive) cv.CullPolicy.z = cv.CullPolicy.w = 0;
            cullViews.push_back(cv);
            preparedBuckets.push_back({
                slotId, argCap, pipe, stage1Pipe, depthOnlyPipe, g.DepthWrite, matRes->Constants.GetCBV(), matRes->Set, g.PushConsts
            });
            argCursor += argCap;
            decCursor += candCount;
        }
        if (cullViews.empty()) {
            return {};
        }

        if (!activeSlot.IndirectMaterialBuffer.IsValid() ||
            activeSlot.IndirectMaterialCapacity < fs.InstanceSlice.InstanceCount) {
            uint32_t newCap = std::max(256u, activeSlot.IndirectMaterialCapacity);
            while (newCap < fs.InstanceSlice.InstanceCount) {
                newCap *= 2u;
            }
            activeSlot.IndirectMaterialBuffer.Shutdown();
            if (!activeSlot.IndirectMaterialBuffer.Init(RHIBufferDesc::Structured(
                    newCap, sizeof(ForwardIndirectInstanceMaterial), false,
                    RHIMemoryLocation::HostUpload, "ForwardIndirectMaterials"))) {
                m_Owner->m_CameraIndirectCuller.StampCompletion({});
                return RenderPassResult::Failed("CameraIndirectCull: failed to allocate indirect material buffer");
            }
            activeSlot.IndirectMaterialCapacity = newCap;
            activeSlot.BoundIndirectMaterialSRV = {};
        }
        if (!activeSlot.IndirectMaterialBuffer.UpdateData(
                indirectMaterials.data(),
                indirectMaterials.size() * sizeof(ForwardIndirectInstanceMaterial))) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            return RenderPassResult::Failed("CameraIndirectCull: failed to upload indirect materials");
        }

        if (!fs.InstanceStream->PatchReservedTags(fs.InstanceSlice, instanceTags) ||
            !m_Owner->m_CameraIndirectCuller.Prepare(fs.InstanceSlice, *fs.GeometryArena, cullViews)) {
            return {};
        }

        const bool hasLiveMeta = fs.InstanceSlice.FoliageMetaBuffer && fs.InstanceSlice.FoliageMetaBuffer->IsValid();
        const auto instHandle = fs.InstanceSlice.Buffer->GetHandle();
        const auto matHandle = activeSlot.IndirectMaterialBuffer.GetHandle();
        const auto metaHandle = hasLiveMeta
            ? fs.InstanceSlice.FoliageMetaBuffer->GetHandle()
            : m_Owner->m_FallbackFoliageMetaBuffer.GetHandle();
        nri::Descriptor* metaSRV = hasLiveMeta
            ? fs.InstanceSlice.FoliageMetaBuffer->GetSRV()
            : m_Owner->m_FallbackFoliageMetaBuffer.GetSRV();
        if (activeSlot.BoundIndirectInstanceSRV != instHandle ||
            activeSlot.BoundIndirectMaterialSRV != matHandle ||
            activeSlot.BoundIndirectFoliageMetaSRV != metaHandle) {
            if (!activeSlot.DescriptorPool.UpdateBufferRange(
                    activeSlot.IndirectSpace8Set, 0, 0,
                    { fs.InstanceSlice.Buffer->GetSRV(), activeSlot.IndirectMaterialBuffer.GetSRV(), metaSRV })) {
                m_Owner->m_CameraIndirectCuller.StampCompletion({});
                return RenderPassResult::Failed("CameraIndirectCull: failed to update instance space8 descriptors");
            }
            activeSlot.BoundIndirectInstanceSRV = instHandle;
            activeSlot.BoundIndirectMaterialSRV = matHandle;
            activeSlot.BoundIndirectFoliageMetaSRV = metaHandle;
        }

        auto& graph = *context.Graph;
        const RHIResourceLease metaLease = hasLiveMeta
            ? fs.InstanceSlice.FoliageMetaLease
            : m_Owner->m_FallbackFoliageMetaBuffer.AcquireLease();
        if (!m_Owner->m_CameraIndirectCuller.DeclareCullPass(graph, "CameraIndirectCull") ||
            !m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "OpaqueAndSky") ||
            !graph.DeclareRead("OpaqueAndSky", activeSlot.IndirectSpace8Set) ||
            (metaLease.IsLive() && !graph.DeclareBuffer("OpaqueAndSky", metaLease, RHI::RHIAccess::ShaderResourceRead)) ||
            (fs.UseDecals &&
             (!m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "PreOpaqueReceiverPrep") ||
              !graph.DeclareRead("PreOpaqueReceiverPrep", activeSlot.IndirectSpace8Set) ||
              (metaLease.IsLive() && !graph.DeclareBuffer("PreOpaqueReceiverPrep", metaLease, RHI::RHIAccess::ShaderResourceRead)))) ||
            (fs.UseForwardDepthPrepass &&
             (!m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "ForwardDepthPrepass") ||
              !graph.DeclareRead("ForwardDepthPrepass", activeSlot.IndirectSpace8Set) ||
              (metaLease.IsLive() && !graph.DeclareBuffer("ForwardDepthPrepass", metaLease, RHI::RHIAccess::ShaderResourceRead))))) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            return RenderPassResult::Failed("CameraIndirectCull: RenderGraph declaration failed");
        }

        for (const size_t qi : markedQueueIndices) {
            fs.DrawList.OpaqueQueue[qi].HandledByGPUIndirect = true;
        }
        m_Owner->m_IndirectBuckets = std::move(preparedBuckets);
        m_Owner->m_CameraIndirectCandidateCount = static_cast<uint32_t>(markedQueueIndices.size() + totalFoliageEligible);
        m_Owner->m_CameraIndirectActive = true;
        m_Owner->m_CameraIndirectPreparedThisFrame = true;
        return {};
    }

    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("CameraIndirectCull: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("CameraIndirectCull")) {
            return RenderPassResult::Failed("CameraIndirectCull: begin pass failed");
        }
        if (!m_Owner->m_CameraIndirectActive) {
            return {};
        }
        if (!m_Owner->m_CameraIndirectCuller.RecordCull(*context.Commands)) {
            return RenderPassResult::Failed(m_Owner->m_CameraIndirectCuller.GetDiagnostic().empty()
                ? "CameraIndirectCull: compute cull dispatch failed"
                : m_Owner->m_CameraIndirectCuller.GetDiagnostic());
        }
        m_Owner->m_Frame->FrameState->DispatchCount += 3u;
        return {};
    }

    void ForwardOpaquePass::CameraIndirectCullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    RenderPassResult ForwardOpaquePass::Configure(const RenderPassContext& context) {
        if (!IsInitialized() || !m_DrawListBuilder || !m_ShadowPass || !m_Environment || !m_SkyboxPass) {
            return RenderPassResult::Failed("OpaqueAndSky: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->FrameState) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("OpaqueAndSky: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("OpaqueAndSky: native RHI unavailable");
        }
        return {};
    }

    bool ForwardOpaquePass::DeclareForwardSceneReads(RenderGraph& graph, const char* passName, const SceneFrameState& fs) {
        auto& activeSlot = m_Slots[m_ActiveSlot];
        const bool isPreOpaque = (std::string_view(passName) == "PreOpaqueReceiverPrep") ||
                                 (std::string_view(passName) == "ForwardDepthPrepass");
        const bool batchesOk = isPreOpaque
            ? m_DrawListBuilder->DeclarePreOpaqueBatches(graph, passName, fs.DrawList)
            : m_DrawListBuilder->DeclareOpaqueBatches(graph, passName, fs.DrawList);
        if (!isPreOpaque) {
            if (!UpdateActiveVSMDescriptors(fs.UseVSM ? fs.ActiveVSMManager : nullptr)) {
                return false;
            }
        }
        if (!UpdateActiveBindlessDescriptors()) {
            return false;
        }
        {
            auto& bindless = RHIBindlessRegistry::Get();
            if (bindless.IsInitialized()) {
                if (bindless.GetMaterialHeapBuffer().IsValid() &&
                    !graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                    !graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                if (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                    !graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                    if (srv && !graph.DeclareRead(passName, srv)) {
                        return false;
                    }
                }
            }
        }
        nri::DescriptorSet* activeVsmSet = (!isPreOpaque && fs.UseVSM && fs.ActiveVSMManager)
            ? activeSlot.VSMDescriptorSet
            : activeSlot.VSMFallbackDescriptorSet;
        const bool impostorReadsOk = isPreOpaque || !m_FoliageImpostorPass || !fs.World ||
            m_FoliageImpostorPass->DeclareGraphReads(graph, passName, *fs.World);
        return impostorReadsOk &&
               fs.DeclareForwardPassReads(graph, passName) &&
               batchesOk &&
               graph.DeclareRead(passName, m_DefaultInstanceBuffer.GetCBV()) &&
               graph.DeclareRead(passName, activeSlot.ForwardFogFallbackDescriptorSet) &&
               graph.DeclareRead(passName, isPreOpaque ? m_DisabledFogConstantBuffer.GetCBV() : activeSlot.OpaqueFogConstantBuffer.GetCBV()) &&
               graph.DeclareRead(passName, activeSlot.DefaultDescriptorSet) &&
               (!activeSlot.BindlessSpace9Set || graph.DeclareRead(passName, activeSlot.BindlessSpace9Set)) &&
               (!activeVsmSet || graph.DeclareRead(passName, activeVsmSet));
    }

    bool ForwardOpaquePass::BindCameraIndirectAndDraw(RHICommandBuffer& commands,
                                                      PassRecorder& recorder,
                                                      const SceneFrameState& fs,
                                                      bool stage1PreOpaque,
                                                      bool depthOnlyPrepass,
                                                      uint32_t& drawRef,
                                                      uint32_t& entityRef,
                                                      uint64_t& byteRef,
                                                      std::string& outError) {
        auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!m_CameraIndirectActive || m_IndirectBuckets.empty() ||
            !fs.GeometryArena || !fs.GeometryArena->IsValid() || !activeSlot.IndirectSpace8Set) {
            return true;
        }
        const bool prepassMode = stage1PreOpaque || depthOnlyPrepass;
        bool anyBucket = false;
        for (const auto& bucket : m_IndirectBuckets) {
            nri::Pipeline* targetPipe = depthOnlyPrepass ? bucket.DepthOnlyPipeline
                                                         : (stage1PreOpaque ? bucket.Stage1Pipeline : bucket.Pipeline);
            if (prepassMode ? (bucket.DepthWrite && targetPipe != nullptr) : (targetPipe != nullptr)) {
                anyBucket = true;
                break;
            }
        }
        if (!anyBucket) return true;

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_IndirectPipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, prepassMode ? m_DisabledFogConstantBuffer.GetCBV() : activeSlot.OpaqueFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());
        nri::DescriptorSet* indirectVsmSet = (prepassMode || !fs.UseVSM || !fs.ActiveVSMManager)
            ? activeSlot.VSMFallbackDescriptorSet
            : activeSlot.VSMDescriptorSet;
        if (!recorder.BindDescriptor(1, prepassMode ? activeSlot.DDGICaptureOcclusionSet : activeSlot.ForwardOcclusionDescriptorSet) ||
            !recorder.BindDescriptor(2, activeSlot.ForwardFogFallbackDescriptorSet) ||
            ((fs.ActiveClusteredLightSet || activeSlot.ClusteredLightFallbackDescriptorSet) &&
             !recorder.BindDescriptor(4, fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet)) ||
            (indirectVsmSet && !recorder.BindDescriptor(5, indirectVsmSet)) ||
            (activeSlot.BindlessSpace9Set && !recorder.BindDescriptor(6, activeSlot.BindlessSpace9Set)) ||
            !recorder.BindDescriptor(7, activeSlot.IndirectSpace8Set)) {
            outError = "camera GPU indirect descriptor bind failed";
            return false;
        }
        if (!fs.GeometryArena->BindVertexAndIndexBuffers(commands) ||
            !m_CameraIndirectCuller.BindInstanceLookupVertexStream(commands, 1u)) {
            outError = "camera GPU indirect geometry stream bind failed";
            return false;
        }
        for (const auto& bucket : m_IndirectBuckets) {
            nri::Pipeline* bucketPipe = depthOnlyPrepass ? bucket.DepthOnlyPipeline
                                                         : (stage1PreOpaque ? bucket.Stage1Pipeline : bucket.Pipeline);
            if (!bucketPipe || (prepassMode && !bucket.DepthWrite)) continue;
            commands.SetPipeline(bucketPipe);
            commands.SetRootDescriptor(2, bucket.MaterialCBV);
            if (!recorder.BindDescriptor(0, bucket.MaterialSet)) {
                outError = "camera GPU indirect material bind failed";
                return false;
            }
            commands.SetRootConstants(0, &bucket.PushConsts, sizeof(bucket.PushConsts));
            byteRef += sizeof(bucket.PushConsts);
            if (!m_CameraIndirectCuller.RecordDrawIndexed(commands, bucket.CullViewSlot)) {
                outError = "camera GPU indirect draw failed";
                return false;
            }
            ++drawRef;
            entityRef += bucket.CandidateCount;
        }

        // Restore baseline Forward pipeline layout & global root descriptors before remaining CPU batches/skybox.
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, prepassMode ? m_DisabledFogConstantBuffer.GetCBV() : activeSlot.OpaqueFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DefaultDescriptorSet && !recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
            outError = "forward default descriptor restore failed";
            return false;
        }
        return true;
    }

} // namespace Kite::Passes
