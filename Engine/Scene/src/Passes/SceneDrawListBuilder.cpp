#include "SceneDrawListBuilder.hpp"
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialSurfaceShader.hpp>
#include <Axle/ShaderSurface.hpp>
#include <algorithm>

namespace Axle::Passes {
    using namespace RHI;
    static constexpr uint32_t kForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

    bool SceneDrawListBuilder::Init(const RHIDevice&) {
        Shutdown();
        RHIDescriptorPoolDesc customPool;
        customPool.MaxDescriptorSets = 4096;
        customPool.MaxConstantBuffers = 16384;
        customPool.MaxTextures = 16384;
        customPool.MaxSamplers = 1024;
        if (!m_CustomDescriptorPool.Init(customPool) ||
            !m_CustomSampler.Init(RHISamplerDesc::Anisotropic16x()) ||
            !m_CustomShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
            Shutdown();
            return false;
        }
        for (const auto policy : {
                 ShaderSamplerPolicy::LinearRepeat,
                 ShaderSamplerPolicy::LinearClamp,
                 ShaderSamplerPolicy::PointRepeat,
                 ShaderSamplerPolicy::PointClamp }) {
            if (!m_CustomPolicySamplers[policy].Init(*MaterialSamplerDescription(policy))) {
                Shutdown();
                return false;
            }
        }
        m_Initialized = true;
        return true;
    }

    void SceneDrawListBuilder::Shutdown() {
        m_MaterialDraws.clear();
        m_DDGICaptureDraws.clear();
        m_CustomDraws.clear();
        m_CustomDescriptorPool.Shutdown();
        m_CustomSampler.Shutdown();
        m_CustomShadowSampler.Shutdown();
        m_CustomPolicySamplers.clear();
        m_MaterialDiagnostics.clear();
        m_MaterialFeedback.clear();
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;
        m_Initialized = false;
    }

    void SceneDrawListBuilder::BeginView(bool clearDiagnosticsAndFeedback) {
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;
        if (clearDiagnosticsAndFeedback) {
            m_MaterialDiagnostics.clear();
            m_MaterialFeedback.clear();
        }
    }

    void SceneDrawListBuilder::ResetCustomDescriptorPool() {
        if (m_CustomDescriptorPool.GetAllocatedSetCount()) {
            m_CustomDescriptorPool.Reset();
        }
    }

    bool SceneDrawListBuilder::DeclareMesh(RenderGraph& graph, const RHIDevice& device, std::string_view pass, const RHIMeshView& mesh) {
        auto& resources = device.GetResources();
        return graph.DeclareBuffer(pass, resources.Acquire(mesh.GetVertexHandle()), RHIAccess::VertexBuffer) &&
               graph.DeclareBuffer(pass, resources.Acquire(mesh.GetIndexHandle()), RHIAccess::IndexBuffer);
    }

    void SceneDrawListBuilder::FilterCustomCapabilities(const RenderWorld& world,
                                                        CustomProgramCache& cache,
                                                        const RHIDevice& device,
                                                        bool& ioUseSSR,
                                                        bool& ioUsePlanarResolve,
                                                        bool& ioUseSSS,
                                                        bool& ioUseSurfaceNormal,
                                                        bool hasValidNormalTarget,
                                                        ViewContext& viewCtx) const {
        if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) return;
        for (const auto& mesh : world.Meshes) {
            if (!mesh.Material.UseCustomShader) continue;
            const auto& native = mesh.Material.RHIMaterialAsset;
            if (native && native->GetDesc().SurfaceType >= SurfaceType::Transparent) continue;
            const CustomProgramKey key = CustomProgramCache::MakeProgramKey(mesh.Material.CustomShaderPath, device.GetBackend());
            const auto selected = cache.SelectProgram(true, key.ShaderPath, key, cache.ComputeFingerprint(key));
            if (selected.Kind == ProgramSelectionKind::Custom && selected.Generation) {
                if (!selected.Generation->HasReflectionTerms) {
                    if (ioUseSSR) {
                        ioUseSSR = false;
                        viewCtx.Diagnostics().AddFallback("ssr_unavailable: custom shader does not export reflection terms");
                    }
                    if (ioUsePlanarResolve) {
                        ioUsePlanarResolve = false;
                        viewCtx.Diagnostics().AddFallback("planar_reflection_unavailable: custom shader does not export reflection terms");
                    }
                }
                if (ioUseSSS && !selected.Generation->HasSSSTerms) {
                    ioUseSSS = false;
                    viewCtx.Diagnostics().AddFallback("sss_unavailable: custom shader does not export subsurface terms");
                }
                ioUseSurfaceNormal = (ioUseSSR || ioUsePlanarResolve || ioUseSSS) && hasValidNormalTarget;
                if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) break;
            }
        }
    }

    bool SceneDrawListBuilder::BuildQueues(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           const RHISceneConstants& sceneConstants,
                                           bool useSSS,
                                           CustomProgramCache& cache,
                                           const RHIDevice& device,
                                           ViewContext& viewCtx,
                                           SceneDrawList& outList,
                                           std::string* outFailureDiagnostic) {
        outList.OpaqueQueue.clear();
        outList.TransparentQueue.clear();
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;

        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> customFingerprints;
        const glm::vec3 camPos = camera.GetPosition();
        uint32_t nextSubsurfaceKey = 0;

        for (const auto& meshInst : world.Meshes) {
            const auto entityID = static_cast<entt::entity>(meshInst.EntityID);
            auto mesh = meshInst.NativeView;
            if (!mesh || !mesh->IsValid()) continue;

            glm::mat4 worldMat = meshInst.WorldTransform;
            DrawItem item;
            item.DiagnosticEntity = entityID;
            if (useSSS && nextSubsurfaceKey < (1u << 22) - 1u) {
                item.SubsurfaceObjectKey = static_cast<float>(++nextSubsurfaceKey);
            }
            item.StableUUID = meshInst.StableUUID;
            item.Mesh = mesh;
            item.PushConsts.Model = worldMat;
            item.Surface = MaterialResolver::Resolve(meshInst.Material);
            item.BaseSurfaceGeneration = item.Surface.Generation;
            if (!item.Surface.Valid) {
                m_MaterialDiagnostics[meshInst.EntityID] = item.Surface.Diagnostic;
                viewCtx.Diagnostics().AddMaterial(meshInst.EntityID, item.Surface);
                if (outFailureDiagnostic) *outFailureDiagnostic = item.Surface.Diagnostic;
                return false;
            }
            const glm::vec3 diff = glm::vec3(worldMat[3]) - camPos;
            item.DistanceSq = glm::dot(diff, diff);

            if (meshInst.Material.RHIMaterialAsset) {
                auto mat = meshInst.Material;
                auto diagnostic = [&](std::string message) { m_MaterialDiagnostics[meshInst.EntityID] = std::move(message); };
                diagnostic("");
                if (mat.UseCustomShader) {
                    auto selected = cache.SelectDrawProgram(mat.CustomShaderPath, device.GetBackend(), customFingerprints);
                    diagnostic(selected.Diagnostic);
                    if (selected.Kind == ProgramSelectionKind::Custom && selected.Generation) {
                        const auto& plan = selected.Generation->BindingPlan;
                        mat.CustomProperties = SynchronizeCustomProperties(plan.PropertySchema, mat.CustomProperties);
                        m_MaterialFeedback[meshInst.EntityID] = { mat.CustomProperties, selected.Generation->GenerationID };
                        EngineMaterialValues engine;
                        engine.Model = worldMat;
                        engine.ViewProjection = sceneConstants.ViewProjection;
                        engine.View = sceneConstants.View;
                        engine.Projection = sceneConstants.Projection;
                        engine.CameraPosition = sceneConstants.CameraPosition;
                        engine.SunDirection = sceneConstants.SunDirection;
                        engine.SunColor = sceneConstants.SunColor;
                        engine.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
                        auto resolved = ResolveShaderSurface(item.Surface, SurfaceEvaluation::CustomShader,
                            selected.Generation->GenerationID, plan, engine, mat.CustomProperties);
                        if (auto* surface = std::get_if<ResolvedShaderSurface>(&resolved)) {
                            if (surface->Surface.Fallback) {
                                const auto unsupported = surface->Surface.UnsupportedFeatures;
                                const auto message = surface->Surface.Diagnostic;
                                item.Surface.Fallback = true;
                                item.Surface.UnsupportedFeatures = unsupported;
                                item.Surface.Diagnostic = message;
                                item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                                item.Surface.ShaderGeneration = 0;
                                item.CustomGeneration.reset();
                                item.UseCustomShader = false;
                                diagnostic(item.Surface.Diagnostic);
                                m_MaterialFeedback[meshInst.EntityID].Generation = 0;
                            } else {
                                item.Surface = std::move(surface->Surface);
                                item.PackedConstants = std::move(surface->Constants);
                                item.TextureRequests = std::move(surface->Textures);
                                item.CustomGeneration = selected.Generation;
                                item.UseCustomShader = true;
                                if (!item.Surface.Diagnostic.empty()) diagnostic(item.Surface.Diagnostic);
                            }
                        } else {
                            const auto& error = std::get<MaterialBindingError>(resolved);
                            diagnostic(error.Code + ": " + error.Message);
                            m_MaterialFeedback[meshInst.EntityID].Generation = 0;
                        }
                    }
                }
            } else if (meshInst.Material.UseCustomShader) {
                m_MaterialDiagnostics[meshInst.EntityID] = "CUSTOM_SURFACE_INPUT_MISSING: native material input unavailable; using procedural adapter";
            }

            if (const auto diagnostic = m_MaterialDiagnostics.find(meshInst.EntityID); diagnostic != m_MaterialDiagnostics.end()) {
                item.Surface.Diagnostic = diagnostic->second;
            }
            if (!item.Surface.Diagnostic.empty()) item.Surface.Fallback = true;

            item.Surface.ApplyToPushConstants(item.PushConsts);
            item.PushConsts.Model = worldMat;
            item.SurfaceType = item.Surface.Surface;
            item.CullMode = item.Surface.Cull;
            item.DepthWrite = item.Surface.DepthWrite;
            item.RenderQueue = item.Surface.RenderQueue;

            if (item.SurfaceType == Axle::SurfaceType::Transparent || item.SurfaceType == Axle::SurfaceType::Additive) {
                outList.TransparentQueue.push_back(std::move(item));
            } else {
                outList.OpaqueQueue.push_back(std::move(item));
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::PopulateBuiltinMaterialResource(ResolvedSurface& surface,
                                                             MaterialDrawResources& resource,
                                                             bool refractionReady,
                                                             const BuiltinMaterialBindContext& ctx,
                                                             const RHIObjectPushConstants* cutoutParams,
                                                             float subsurfaceObjectKey) const {
        if (!ctx.ForwardDescriptorPool || !ctx.MaterialTextures ||
            !ctx.IrradianceSRV || !ctx.PrefilterSRV || !ctx.BrdfLUTSRV ||
            !ctx.CascadeShadowSRV || !ctx.LocalShadowSRV) {
            return false;
        }
        RHIMaterialConstants materialData = surface.ToMaterialConstants();
        const float emissiveStrength =
            glm::max(surface.EmissionColor.r, std::max(surface.EmissionColor.g, surface.EmissionColor.b)) *
            surface.EmissionIntensity;
        if (cutoutParams) {
            materialData.Reserved[2] = glm::vec4(cutoutParams->MaterialExtra.x, cutoutParams->MaterialExtra.y, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(cutoutParams->ColorPrimary.a, cutoutParams->MaterialExtra.z,
                                                 cutoutParams->MaterialExtra.w, cutoutParams->Params.x);
        } else {
            materialData.Reserved[2] = glm::vec4(0.0f, 0.0f, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(surface.BaseColor.a, surface.AlphaCutoff,
                                                 static_cast<float>(surface.Surface), 1.0f);
        }
        materialData.Reserved[2].w = subsurfaceObjectKey;
        resource.IsReactive = (surface.Surface == SurfaceType::Transparent ||
                               surface.Surface == SurfaceType::Additive ||
                               emissiveStrength > 1.0f);

        std::vector<nri::Descriptor*> srvs(kForwardTextureCount);
        for (uint32_t slot = 0; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
            std::shared_ptr<const RHITexture> texture;
            if (materialData.Flags.x & (1u << slot)) {
                const auto& binding = surface.Textures[slot];
                texture = binding.Native;
                if (!texture) {
                    std::string diagnostic;
                    texture = ctx.MaterialTextures->Get(binding.Path, slot == 0 || slot == 5, &diagnostic);
                    if (!diagnostic.empty()) { surface.Fallback = true; surface.Diagnostic = std::move(diagnostic); }
                }
            }
            if (texture && ctx.FeedbackFilter.IsFeedbackTexture(*texture)) texture.reset();
            if (!texture) {
                materialData.Flags.x &= ~(1u << slot);
                texture = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(slot));
            }
            if (!texture || !texture->GetSRV()) return false;
            resource.Textures[slot] = texture;
            surface.Textures[slot].Native = texture;
            srvs[slot < 6 ? slot : slot + 3] = texture->GetSRV();
        }
        srvs[6] = ctx.IrradianceSRV;
        srvs[7] = ctx.PrefilterSRV;
        srvs[8] = ctx.BrdfLUTSRV;
        srvs[13] = (refractionReady && ctx.OpaqueSceneColor) ? ctx.OpaqueSceneColor->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        srvs[14] = (refractionReady && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
        srvs[15] = ctx.CascadeShadowSRV;
        srvs[16] = ctx.LocalShadowSRV;
        materialData.RefractionFrame = glm::vec4(static_cast<float>(ctx.Width), static_cast<float>(ctx.Height),
                                                 refractionReady ? 1.0f : 0.0f, 0.0f);
        if (!FinalizeSurfaceTextureBindings(surface, resource.Textures, materialData.Flags.x)) return false;
        if (!ctx.ForwardDescriptorPool->UpdateTextureRange(resource.Set, 0, 0, srvs)) return false;
        if (!resource.Constants.UpdateData(&materialData, sizeof(materialData))) return false;
        return true;
    }

    bool SceneDrawListBuilder::PrepareQueueResources(RenderGraph& graph,
                                                     std::string_view passName,
                                                     std::vector<DrawItem>& queue,
                                                     bool refractionReady,
                                                     const SceneDrawPrepareContext& ctx,
                                                     ViewContext& viewCtx,
                                                     std::string* outError) {
        if (!ctx.Device || !ctx.ForwardPipelineLayout || !ctx.ForwardDescriptorPool ||
            !ctx.MaterialTextures || !ctx.CreateBuiltinPipeline) {
            if (outError) *outError = "invalid scene draw preparation context";
            return false;
        }
        BuiltinMaterialBindContext builtinCtx;
        builtinCtx.MaterialTextures = ctx.MaterialTextures;
        builtinCtx.FeedbackFilter = ctx.FeedbackFilter;
        builtinCtx.ForwardDescriptorPool = ctx.ForwardDescriptorPool;
        builtinCtx.IrradianceSRV = ctx.IrradianceSRV;
        builtinCtx.PrefilterSRV = ctx.PrefilterSRV;
        builtinCtx.BrdfLUTSRV = ctx.BrdfLUTSRV;
        builtinCtx.OpaqueSceneColor = ctx.OpaqueSceneColor;
        builtinCtx.OpaqueSceneDepth = ctx.OpaqueSceneDepth;
        builtinCtx.CascadeShadowSRV = ctx.CascadeShadowSRV;
        builtinCtx.LocalShadowSRV = ctx.LocalShadowSRV;
        builtinCtx.Width = ctx.Width;
        builtinCtx.Height = ctx.Height;

        const bool reflectionMRT = ctx.UseSSR || ctx.UsePlanarResolve;
        const bool transparent = (passName == "Transparent");

        for (auto& item : queue) {
            if (!DeclareMesh(graph, *ctx.Device, passName, *item.Mesh)) {
                if (outError) *outError = graph.GetError();
                return false;
            }

            bool customReady = false;
            if (item.UseCustomShader && item.CustomGeneration) {
                auto prepareCustom = [&]() -> bool {
                    const auto& generation = *item.CustomGeneration;
                    const bool supportsFog = std::any_of(generation.Reflection.ConstantBuffers.begin(),
                        generation.Reflection.ConstantBuffers.end(), [](const auto& buffer) {
                            return buffer.Name == "VolumetricFogConstants" && IsMaterialSurfaceEngineBuffer(buffer);
                        });
                    if (ctx.UseFog && transparent && !supportsFog) {
                        viewCtx.Diagnostics().AddFallback("froxel_custom_transparency_unsupported: custom shader has no fog surface contract");
                    }
                    const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;
                    nri::Pipeline* pipeline = CreateCustomMaterialPipeline(
                        generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                        item.SurfaceType, item.CullMode, item.DepthWrite,
                        false, reflectionMRT && item.SurfaceType < SurfaceType::Transparent,
                        ctx.ReverseWinding, sssMRT);
                    if (!pipeline || !generation.PipelineLayout || !generation.PipelineLayout->IsValid()) return false;

                    if (m_CustomDrawCursor == m_CustomDraws.size()) {
                        m_CustomDraws.push_back(std::make_unique<CustomDrawResources>());
                    }
                    item.DrawResourceIndex = static_cast<uint32_t>(m_CustomDrawCursor);
                    auto& resource = *m_CustomDraws[m_CustomDrawCursor++];
                    resource.Generation = item.CustomGeneration;
                    resource.Textures.clear();
                    resource.Sets.clear();

                    const auto& buffers = item.PackedConstants.Buffers;
                    resource.ConstantBuffers.resize(buffers.size());
                    for (size_t i = 0; i < buffers.size(); ++i) {
                        const auto size = (buffers[i].Bytes.size() + 255u) & ~size_t(255u);
                        auto& buffer = resource.ConstantBuffers[i];
                        if ((!buffer.IsValid() || buffer.GetDesc().Size < size) &&
                            !buffer.Init(RHIBufferDesc::Constant(size, RHIMemoryLocation::HostUpload, "CustomMaterialBuffer"))) {
                            return false;
                        }
                        if (!buffer.UpdateData(buffers[i].Bytes.data(), buffers[i].Bytes.size())) return false;
                    }
                    for (const auto& request : item.TextureRequests) {
                        std::shared_ptr<const RHITexture> texture = request.Native;
                        if (!texture) {
                            std::string diagnostic;
                            texture = ctx.MaterialTextures->Get(request.ResolvedPath, request.Role == TextureRole::Color, &diagnostic);
                            if (!diagnostic.empty()) { item.Surface.Fallback = true; item.Surface.Diagnostic = std::move(diagnostic); }
                        }
                        if (texture && ctx.FeedbackFilter.IsFeedbackTexture(*texture)) {
                            texture = texture->GetDesc().IsCubeMap
                                ? RHIMaterial::GetDefaultPrefilterCubemap()
                                : RHIMaterial::GetDefaultBlackTexture();
                            viewCtx.Diagnostics().AddFallback("capture_feedback_suppressed: dynamic cubemap material input");
                        }
                        if (!texture) {
                            texture = request.Role == TextureRole::TangentNormal
                                ? RHIMaterial::GetDefaultFlatNormalTexture()
                                : RHIMaterial::GetDefaultWhiteTexture();
                        }
                        if (!texture || !texture->GetSRV()) return false;
                        resource.Textures.push_back(std::move(texture));
                    }

                    for (size_t setIndex = 0; setIndex < generation.LayoutDescription.DescriptorSets.size(); ++setIndex) {
                        auto* set = m_CustomDescriptorPool.AllocateDescriptorSet(*generation.PipelineLayout, static_cast<uint32_t>(setIndex));
                        if (!set) return false;
                        resource.Sets.push_back(set);
                        const auto& description = generation.LayoutDescription.DescriptorSets[setIndex];
                        for (size_t rangeIndex = 0; rangeIndex < description.Ranges.size(); ++rangeIndex) {
                            const auto& range = description.Ranges[rangeIndex];
                            nri::Descriptor* descriptor = nullptr;
                            const ShaderAddress address{ description.RegisterSpace, range.baseRegisterIndex };
                            if (range.descriptorType == nri::DescriptorType::CONSTANT_BUFFER) {
                                for (size_t i = 0; i < buffers.size(); ++i) {
                                    if (buffers[i].Address == address) descriptor = resource.ConstantBuffers[i].GetCBV();
                                }
                                if (!descriptor && address == ShaderAddress{3, 0}) descriptor = ctx.LightCBV;
                                if (!descriptor && address == ShaderAddress{0, 4}) descriptor = ctx.CascadeShadowCBV;
                                if (!descriptor && address == ShaderAddress{0, 5}) descriptor = ctx.LocalShadowCBV;
                                if (!descriptor && address == ShaderAddress{0, 6}) descriptor = ctx.ReflectionProbeCBV;
                                if (!descriptor && address == ShaderAddress{0, 8}) descriptor = ctx.ActiveForwardDDGICBV;
                                if (!descriptor && supportsFog && address == ShaderAddress{0, 7}) {
                                    descriptor = !transparent ? ctx.DisabledFogCBV
                                        : (item.SurfaceType == SurfaceType::Additive ? ctx.AdditiveFogCBV : ctx.TransparentFogCBV);
                                }
                            } else if (range.descriptorType == nri::DescriptorType::TEXTURE) {
                                for (size_t i = 0; i < item.TextureRequests.size(); ++i) {
                                    if (item.TextureRequests[i].Address == address) descriptor = resource.Textures[i]->GetSRV();
                                }
                                if (!descriptor && supportsFog && address.RegisterSpace == 5 && address.RegisterIndex < 2) {
                                    if (transparent && ctx.UseFog) {
                                        descriptor = address.RegisterIndex == 0 ? ctx.FroxelIntegratedSRV : ctx.FroxelResolvedSRV;
                                    } else {
                                        const auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
                                        descriptor = emptyFog ? emptyFog->GetSRV() : nullptr;
                                    }
                                }
                                if (!descriptor && address.RegisterSpace == 4) {
                                    if (address.RegisterIndex == 0) descriptor = ctx.UseGTAO ? ctx.GTAOResolvedSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                    else if (address.RegisterIndex == 1) descriptor = (ctx.UseGTAO && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                    else if (address.RegisterIndex == 6) descriptor = ctx.AreaLightLTC ? ctx.AreaLightLTC->GetSRV() : nullptr;
                                    else if (address.RegisterIndex == 7) descriptor = ctx.UseDDGI ? ctx.DDGIIrradianceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                    else if (address.RegisterIndex == 8) descriptor = ctx.UseDDGI ? ctx.DDGIDistanceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                    else if (address.RegisterIndex >= 2 && address.RegisterIndex < 2u + MaxActiveReflectionProbes) {
                                        const uint32_t probeIdx = address.RegisterIndex - 2u;
                                        const auto& probeTex = probeIdx < ctx.ActiveReflectionProbePrefilters.size()
                                            ? ctx.ActiveReflectionProbePrefilters[probeIdx]
                                            : std::shared_ptr<RHI::RHITexture>{};
                                        auto resolvedProbe = (probeTex && probeTex->IsValid() && !ctx.FeedbackFilter.IsFeedbackTexture(*probeTex))
                                            ? probeTex : RHIMaterial::GetDefaultPrefilterCubemap();
                                        descriptor = resolvedProbe ? resolvedProbe->GetSRV() : nullptr;
                                    }
                                }
                                if (!descriptor && address.RegisterSpace == 2) {
                                    if (address.RegisterIndex == 0) descriptor = ctx.IrradianceSRV;
                                    else if (address.RegisterIndex == 1) descriptor = ctx.PrefilterSRV;
                                    else if (address.RegisterIndex == 2) descriptor = ctx.BrdfLUTSRV;
                                    else if (address.RegisterIndex == 3) descriptor = ctx.CascadeShadowSRV;
                                    else if (address.RegisterIndex == 4) descriptor = ctx.LocalShadowSRV;
                                }
                            } else if (range.descriptorType == nri::DescriptorType::SAMPLER) {
                                descriptor = m_CustomSampler.GetNative();
                                if (address.RegisterSpace == 2 && address.RegisterIndex == 1) {
                                    descriptor = m_CustomShadowSampler.GetNative();
                                }
                                if (address.RegisterSpace == 2 && address.RegisterIndex == 0) {
                                    descriptor = m_CustomPolicySamplers.at(ShaderSamplerPolicy::LinearClamp).GetNative();
                                }
                                for (const auto& sampler : generation.BindingPlan.Samplers) {
                                    if (sampler.Address == address && sampler.Policy != ShaderSamplerPolicy::Default) {
                                        const auto found = m_CustomPolicySamplers.find(sampler.Policy);
                                        if (found == m_CustomPolicySamplers.end()) return false;
                                        descriptor = found->second.GetNative();
                                    }
                                }
                            }
                            if (!descriptor || range.descriptorNum != 1) return false;
                            if (!m_CustomDescriptorPool.UpdateTexture(set, static_cast<uint32_t>(rangeIndex), 0, descriptor)) return false;
                        }
                    }
                    if (!FinalizeSurfaceTextureBindings(item.Surface, resource.Textures, item.Surface.TextureFlags)) return false;
                    item.PreparedPipeline = pipeline;
                    item.PipelineLease = ctx.Device->GetResources().AcquireNative(pipeline);
                    for (const auto& buffer : resource.ConstantBuffers) {
                        if (!graph.DeclareRead(passName, buffer.GetCBV())) return false;
                    }
                    for (auto* set : resource.Sets) {
                        if (!graph.DeclareRead(passName, set)) return false;
                    }
                    return item.PipelineLease.IsLive();
                };

                customReady = prepareCustom();
                if (!customReady) {
                    if (!graph.GetError().empty()) {
                        if (outError) *outError = graph.GetError();
                        return false;
                    }
                    item.UseCustomShader = false;
                    item.Surface.Valid = true;
                    item.Surface.Fallback = true;
                    item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                    item.Surface.ShaderGeneration = 0;
                    item.Surface.UnsupportedFeatures = 0;
                    item.Surface.Generation = item.BaseSurfaceGeneration;
                    item.Surface.Diagnostic = "CUSTOM_DRAW_FALLBACK: pipeline/resource preparation failed; using built-in material";
                    const auto entity = static_cast<uint32_t>(item.DiagnosticEntity);
                    m_MaterialDiagnostics[entity] = item.Surface.Diagnostic;
                    if (auto feedback = m_MaterialFeedback.find(entity); feedback != m_MaterialFeedback.end()) {
                        feedback->second.Generation = 0;
                    }
                }
            }
            if (customReady) continue;

            const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;
            nri::Pipeline* needed =
                (!ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA16_SFLOAT &&
                 item.SurfaceType == Axle::SurfaceType::Opaque && item.CullMode == Axle::CullMode::None && item.DepthWrite &&
                 ctx.SampleCount == 1 && ctx.DefaultPipelineHDR)
                    ? ctx.DefaultPipelineHDR
                    : (!ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA8_UNORM &&
                       item.SurfaceType == Axle::SurfaceType::Opaque && item.CullMode == Axle::CullMode::None && item.DepthWrite &&
                       ctx.SampleCount == 1 && ctx.DefaultPipelineSDR)
                        ? ctx.DefaultPipelineSDR
                        : ctx.CreateBuiltinPipeline(ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                              item.SurfaceType, item.CullMode, item.DepthWrite,
                              reflectionMRT && item.SurfaceType < SurfaceType::Transparent, ctx.ReverseWinding, sssMRT);

            if (!needed) {
                if (outError) *outError = "built-in pipeline creation failed";
                return false;
            }
            if (m_MaterialDrawCursor == m_MaterialDraws.size()) {
                auto resource = std::make_unique<MaterialDrawResources>();
                if (!resource->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "MaterialConstants"))) {
                    if (outError) *outError = "material constant buffer init failed";
                    return false;
                }
                resource->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
                if (!resource->Set) {
                    AXLE_CORE_ERROR("Material descriptor capacity exhausted; view rejected.");
                    if (outError) *outError = "material descriptor capacity exhausted";
                    return false;
                }
                m_MaterialDraws.push_back(std::move(resource));
            }
            item.DrawResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
            auto& resource = *m_MaterialDraws[m_MaterialDrawCursor++];
            if (!PopulateBuiltinMaterialResource(item.Surface, resource, refractionReady, builtinCtx, &item.PushConsts, item.SubsurfaceObjectKey)) {
                if (outError) *outError = "built-in material descriptor update failed";
                return false;
            }
            item.PreparedPipeline = needed;
            item.PipelineLease = ctx.Device->GetResources().AcquireNative(needed);
            if (!item.PipelineLease.IsLive() ||
                !graph.DeclareRead(passName, resource.Constants.GetCBV()) ||
                !graph.DeclareRead(passName, resource.Set)) {
                if (outError) *outError = graph.GetError();
                return false;
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::BuildDDGICaptureDraws(std::span<DrawItem> opaqueQueue,
                                                     const BuiltinMaterialBindContext& ctx,
                                                     const RHIPipelineLayout& forwardLayout,
                                                     RHIDescriptorPool& forwardPool,
                                                     std::vector<DDGICaptureDraw>& outDraws,
                                                     std::string* outError) {
        outDraws.clear();
        outDraws.reserve(opaqueQueue.size());
        size_t captureCustomDrawIdx = 0;
        for (auto& item : opaqueQueue) {
            DDGICaptureDraw draw{};
            draw.Mesh = item.Mesh.get();
            std::memcpy(draw.PushConstants.data(), &item.PushConsts, sizeof(RHIObjectPushConstants));
            if (!item.UseCustomShader && item.DrawResourceIndex < m_MaterialDraws.size()) {
                const auto& res = *m_MaterialDraws[item.DrawResourceIndex];
                draw.MaterialCBV = res.Constants.GetCBV();
                draw.MaterialSet = res.Set;
            } else {
                if (captureCustomDrawIdx == m_DDGICaptureDraws.size()) {
                    auto res = std::make_unique<MaterialDrawResources>();
                    if (!res->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "DDGICaptureMaterial")) ||
                        !(res->Set = forwardPool.AllocateDescriptorSet(forwardLayout, 0))) {
                        if (outError) *outError = "DDGICapture material allocation failed";
                        return false;
                    }
                    m_DDGICaptureDraws.push_back(std::move(res));
                }
                auto& capRes = *m_DDGICaptureDraws[captureCustomDrawIdx++];
                if (!PopulateBuiltinMaterialResource(item.Surface, capRes, false, ctx)) {
                    if (outError) *outError = "DDGICapture material binding preparation failed";
                    return false;
                }
                draw.MaterialCBV = capRes.Constants.GetCBV();
                draw.MaterialSet = capRes.Set;
            }
            outDraws.push_back(draw);
        }
        return true;
    }

    bool SceneDrawListBuilder::RenderDrawItem(RHICommandBuffer& commands,
                                              const DrawItem& item,
                                              const ForwardDrawBindState& state,
                                              const PassRecordOps& ops,
                                              uint32_t& ioDrawCallCount,
                                              uint32_t& ioRenderedEntityCount,
                                              uint64_t& ioStreamedTransformBytes) const {
        if (!ops.BindDescriptor) return false;
        if (item.UseCustomShader) {
            const auto& generation = *item.CustomGeneration;
            const auto& resource = *m_CustomDraws[item.DrawResourceIndex];
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *generation.PipelineLayout);
            const_cast<RHIDescriptorPool&>(m_CustomDescriptorPool).Bind(commands.GetNative());
            for (size_t i = 0; i < resource.Sets.size(); ++i) {
                if (!ops.BindDescriptor(static_cast<uint32_t>(i), resource.Sets[i], nri::BindPoint::GRAPHICS)) return false;
            }
            commands.SetPipeline(item.PreparedPipeline);
            item.Mesh->Bind(commands);
            item.Mesh->Draw(commands);

            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *state.ForwardPipelineLayout);
            state.ForwardDescriptorPool->Bind(commands.GetNative());
            commands.SetRootDescriptor(0, state.SceneCBV);
            commands.SetRootDescriptor(1, state.LightCBV);
            commands.SetRootDescriptor(3, state.CascadeShadowCBV);
            commands.SetRootDescriptor(4, state.LocalShadowCBV);
            commands.SetRootDescriptor(5, state.ReflectionProbeCBV);
            commands.SetRootDescriptor(6, state.ActiveForwardFogCBV);
            commands.SetRootDescriptor(7, state.ActiveForwardDDGICBV);
        } else {
            const auto& resource = *m_MaterialDraws[item.DrawResourceIndex];
            commands.SetPipeline(item.PreparedPipeline);
            commands.SetRootDescriptor(2, resource.Constants.GetCBV());
            if (!ops.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS) ||
                !ops.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                !ops.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS)) {
                return false;
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += sizeof(item.PushConsts);
            item.Mesh->Bind(commands);
            item.Mesh->Draw(commands);
        }
        if (!commands.IsRecording()) return false;
        ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
        ++ioRenderedEntityCount;
        return true;
    }

    bool SceneDrawListBuilder::UpdateAllMaterialTextures(RHIDescriptorPool& forwardPool,
                                                         nri::DescriptorSet* defaultSet,
                                                         uint32_t rangeIndex,
                                                         uint32_t baseSlot,
                                                         const std::vector<nri::Descriptor*>& descriptors) const {
        if (defaultSet && !forwardPool.UpdateTextureRange(defaultSet, rangeIndex, baseSlot, descriptors)) return false;
        for (const auto& draw : m_MaterialDraws) {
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
        for (const auto& draw : m_MaterialDraws) {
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
                    material->CustomProperties = feedback->second.Properties;
                    material->CustomShaderGeneration = feedback->second.Generation;
                    if (material->MaterialAsset) material->MaterialAsset->SetCustomProperties(feedback->second.Properties);
                }
            }
        }
    }

    nri::DescriptorSet* SceneDrawListBuilder::GetMaterialSet(const DrawItem& item) const {
        if (!item.UseCustomShader && item.DrawResourceIndex < m_MaterialDraws.size()) {
            return m_MaterialDraws[item.DrawResourceIndex]->Set;
        }
        return nullptr;
    }
}
