#include <Kite/CanvasRenderer.hpp>
#include <Kite/CanvasRenderPacket.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Shader.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/Log.hpp>
#include "CanvasShaderSource.hpp"
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace Kite {
    using namespace RHI;

    struct CanvasRenderer::Storage {
        struct BufferSlot {
            RHIBuffer Vertices;
            RHIBuffer Indices;
            RHICompletionToken LastUsedToken{};
            bool NeedsCompletionStamp = false;
        };

        uint64_t Epoch = 0;
        void* Context = nullptr;
        RHIFrameContext Frame;
        RHIPipelineLayout Layout;
        RHISampler Sampler;
        RHIShaderBytecode VS, PS;
        std::vector<BufferSlot> BufferRing;
        size_t ActiveBufferSlot = 0;
        RHIDescriptorRing DescriptorRing;
        std::vector<std::shared_ptr<RHITexture>> Images;
        std::unique_ptr<Shader> GLShader;
        GLuint VAO = 0, VBO = 0, IBO = 0;

        ~Storage() {
            if (Context && Window::HasActiveContext() && glfwGetCurrentContext() == Context) {
                if (VAO) glDeleteVertexArrays(1, &VAO);
                if (VBO) glDeleteBuffers(1, &VBO);
                if (IBO) glDeleteBuffers(1, &IBO);
            }
        }

        bool InitNative() {
            auto& device = RHIDevice::Get();
            Epoch = device.GetEpoch();
            if (!Frame.Init() || !Sampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) return false;
            BufferRing.resize(3);

            nri::RootDescriptorDesc root{};
            root.registerIndex = 0;
            root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            root.shaderStages = nri::StageBits::VERTEX_SHADER;

            nri::DescriptorRangeDesc range{};
            range.baseRegisterIndex = 0;
            range.descriptorNum = 1;
            range.descriptorType = nri::DescriptorType::TEXTURE;
            range.shaderStages = nri::StageBits::FRAGMENT_SHADER;

            nri::DescriptorSetDesc set{};
            set.registerSpace = 1;
            set.ranges = &range;
            set.rangeNum = 1;

            nri::RootSamplerDesc sampler{};
            sampler.registerIndex = 0;
            sampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;
            sampler.desc = RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();

            nri::PipelineLayoutDesc desc{};
            desc.rootDescriptors = &root;
            desc.rootDescriptorNum = 1;
            desc.descriptorSets = &set;
            desc.descriptorSetNum = 1;
            desc.rootSamplers = &sampler;
            desc.rootSamplerNum = 1;
            desc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (!Layout.Init(desc)) return false;

            RHIShaderCompileDesc shader;
            shader.Source = CanvasShaders::HLSL;
            shader.Format = (device.GetBackend() == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
            shader.Stage = RHIShaderStage::Vertex;
            shader.EntryPoint = "VSMain";
            auto vertex = RHIShaderCompiler::Get().Compile(shader);
            if (!vertex.Success) return false;
            VS = std::move(vertex.Bytecode);

            shader.Stage = RHIShaderStage::Fragment;
            shader.EntryPoint = "PSMain";
            auto pixel = RHIShaderCompiler::Get().Compile(shader);
            if (!pixel.Success) return false;
            PS = std::move(pixel.Bytecode);
            return true;
        }

        BufferSlot* AcquireIdleBufferSlot(RHIDevice& device) {
            if (BufferRing.empty()) BufferRing.resize(3);
            const size_t count = BufferRing.size();
            for (size_t step = 0; step < count; ++step) {
                const size_t idx = (ActiveBufferSlot + 1 + step) % count;
                auto& slot = BufferRing[idx];
                if (!slot.NeedsCompletionStamp || device.IsCompleted(slot.LastUsedToken)) {
                    ActiveBufferSlot = idx;
                    return &BufferRing[idx];
                }
            }
            if (count < 8) {
                BufferRing.emplace_back();
                ActiveBufferSlot = BufferRing.size() - 1;
                return &BufferRing[ActiveBufferSlot];
            }
            const size_t fallbackIdx = (ActiveBufferSlot + 1) % BufferRing.size();
            auto& waitSlot = BufferRing[fallbackIdx];
            if (waitSlot.NeedsCompletionStamp) {
                device.WaitForCompletion(waitSlot.LastUsedToken);
            }
            ActiveBufferSlot = fallbackIdx;
            return &BufferRing[ActiveBufferSlot];
        }

        static CanvasSubmission SubmitBatchedPacket(
            std::unique_ptr<Storage>& storage,
            const glm::vec2& extent,
            std::span<const CanvasVertex> vertices,
            std::span<const uint32_t> indices,
            std::span<const ImageSourceData> images,
            std::span<const std::string> runtimeTargets,
            std::span<const CanvasDrawBatch> batches,
            bool clearTarget,
            const glm::vec4& clearColor,
            RHITexture* target
        );
    };

    CanvasRenderer::CanvasRenderer() = default;
    CanvasRenderer::~CanvasRenderer() = default;

    uint32_t CanvasRenderer::GetBufferRingSlotCount() const {
        return m_Storage ? static_cast<uint32_t>(m_Storage->BufferRing.size()) : 0u;
    }

    size_t CanvasRenderer::GetActiveBufferRingSlotIndex() const {
        return m_Storage ? m_Storage->ActiveBufferSlot : 0u;
    }

    CanvasSubmission CanvasRenderer::Storage::SubmitBatchedPacket(
        std::unique_ptr<Storage>& storage,
        const glm::vec2& extent,
        std::span<const CanvasVertex> vertices,
        std::span<const uint32_t> indices,
        std::span<const ImageSourceData> images,
        std::span<const std::string> runtimeTargets,
        std::span<const CanvasDrawBatch> batches,
        bool clearTarget,
        const glm::vec4& clearColor,
        RHITexture* target
    ) {
        if (extent.x <= 0.0f || extent.y <= 0.0f || extent.x > 65535.0f || extent.y > 65535.0f ||
            !std::isfinite(extent.x) || !std::isfinite(extent.y)) {
            return {};
        }
        const auto width = static_cast<uint32_t>(extent.x);
        const auto height = static_cast<uint32_t>(extent.y);
        if (batches.empty() && !clearTarget) return { true, 0 };

        auto& device = RHIDevice::Get();
        if (device.IsNativeReady()) {
            if (!device.CanSubmit() || !target || !target->IsValid() || !target->GetRTV() ||
                target->GetWidth() != width || target->GetHeight() != height) {
                return {};
            }
            if (!storage || storage->Epoch != device.GetEpoch()) {
                auto candidate = std::make_unique<Storage>();
                if (!candidate->InitNative()) return {};
                storage = std::move(candidate);
            }
            auto& state = *storage;
            if (!state.Frame.Begin()) return {};
            bool submitted = false;
            auto cleanup = std::unique_ptr<Storage, std::function<void(Storage*)>>(
                &state, [&](auto*) { if (!submitted) state.Frame.Abandon(); });

            Storage::BufferSlot* bufSlot = nullptr;
            RHIDescriptorPool* descriptorPool = nullptr;
            std::unordered_map<uint32_t, nri::DescriptorSet*> texSetMap;

            if (!batches.empty()) {
                if (vertices.empty() || indices.empty()) return {};
                bufSlot = state.AcquireIdleBufferSlot(device);
                if (!bufSlot) return {};

                const uint64_t vertexBytes = vertices.size() * sizeof(CanvasVertex);
                const uint64_t indexBytes = indices.size() * sizeof(uint32_t);
                if (!bufSlot->Vertices.IsValid() || bufSlot->Vertices.GetSize() < vertexBytes) {
                    const uint64_t allocBytes = std::max<uint64_t>(vertexBytes, 256ull * sizeof(CanvasVertex));
                    if (!bufSlot->Vertices.Init(RHIBufferDesc::Vertex(allocBytes, RHIMemoryLocation::HostUpload, "Canvas ring vertices"), nullptr)) return {};
                }
                if (!bufSlot->Vertices.UpdateData(vertices.data(), vertexBytes, 0)) return {};

                if (!bufSlot->Indices.IsValid() || bufSlot->Indices.GetSize() < indexBytes) {
                    const uint64_t allocBytes = std::max<uint64_t>(indexBytes, 256ull * 6ull * sizeof(uint32_t));
                    if (!bufSlot->Indices.Init(RHIBufferDesc::Index(allocBytes, RHIMemoryLocation::HostUpload, "Canvas ring indices"), nullptr)) return {};
                }
                if (!bufSlot->Indices.UpdateData(indices.data(), indexBytes, 0)) return {};

                state.Images.clear();
                state.Images.push_back(RHIMaterial::GetDefaultWhiteTexture());
                for (const auto& source : images) {
                    auto image = ImageTextureCache::GetNative(source);
                    if (!image) return {};
                    state.Images.push_back(std::move(image));
                }

                std::vector<std::shared_ptr<RHITexture>> runtimeImages;
                runtimeImages.reserve(runtimeTargets.size());
                for (const auto& rtId : runtimeTargets) {
                    auto rt = RuntimeRenderTargetRegistry::Get().FindNativeColor(rtId);
                    if (!rt || !rt->IsValid() || rt.get() == target) {
                        runtimeImages.push_back(RHIMaterial::GetDefaultWhiteTexture());
                    } else {
                        state.Images.push_back(rt);
                        runtimeImages.push_back(std::move(rt));
                    }
                }

                // Allocate one descriptor set per unique texture referenced by batches (not per quad)
                std::vector<uint32_t> uniqueTexIds;
                uniqueTexIds.reserve(batches.size());
                for (const auto& batch : batches) {
                    if (!texSetMap.contains(batch.TextureIndex)) {
                        texSetMap.emplace(batch.TextureIndex, nullptr);
                        uniqueTexIds.push_back(batch.TextureIndex);
                    }
                }

                const uint32_t minSetCapacity = std::max<uint32_t>(64u, static_cast<uint32_t>(uniqueTexIds.size()));
                if (!state.DescriptorRing.IsValid()) {
                    RHIDescriptorRingDesc ringDesc{};
                    ringDesc.PoolDesc.MaxDescriptorSets = minSetCapacity;
                    ringDesc.PoolDesc.MaxTextures = minSetCapacity;
                    ringDesc.PoolDesc.MaxSamplers = 0;
                    ringDesc.MinSlots = 3;
                    ringDesc.MaxSlots = 8;
                    ringDesc.LinearResetOnAcquire = true;
                    ringDesc.DebugName = "CanvasDescriptorRing";
                    if (!state.DescriptorRing.Init(ringDesc)) return {};
                } else if (!state.DescriptorRing.EnsureActiveCapacity(minSetCapacity, minSetCapacity)) {
                    return {};
                }
                if (!state.DescriptorRing.EnsureIdleSlot(false)) return {};
                descriptorPool = state.DescriptorRing.GetActivePool();
                if (!descriptorPool || !descriptorPool->IsValid()) return {};

                for (uint32_t texIdx : uniqueTexIds) {
                    RHITexture* boundTex = nullptr;
                    if (texIdx & kCanvasRuntimeTargetFlag) {
                        const uint32_t rtIdx = texIdx & ~kCanvasRuntimeTargetFlag;
                        if (rtIdx >= runtimeImages.size() || !runtimeImages[rtIdx]) return {};
                        boundTex = runtimeImages[rtIdx].get();
                    } else {
                        if (texIdx >= state.Images.size() || !state.Images[texIdx]) return {};
                        boundTex = state.Images[texIdx].get();
                    }
                    auto* set = descriptorPool->AllocateDescriptorSet(state.Layout, 0);
                    if (!set || !descriptorPool->UpdateTextureRange(set, 0, 0, { boundTex->GetSRV() })) return {};
                    texSetMap[texIdx] = set;
                }
            }

            auto& commands = *state.Frame.GetCommands();
            commands.TransitionTexture(
                target->GetNative(),
                clearTarget ? RHIResourceLayout::Undefined : RHIResourceLayout::ShaderResource,
                RHIResourceLayout::ColorAttachment);

            nri::AttachmentDesc color{};
            color.descriptor = target->GetRTV();
            color.loadOp = clearTarget ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
            color.storeOp = nri::StoreOp::STORE;
            if (clearTarget) {
                color.clearValue.color.f = { clearColor.r, clearColor.g, clearColor.b, clearColor.a };
            }
            nri::RenderingDesc rendering{};
            rendering.colors = &color;
            rendering.colorNum = 1;

            uint32_t draws = 0;
            if (!batches.empty()) {
                const auto constants = glm::vec4(width, height, 0.0f, 0.0f);
                const auto uniform = state.Frame.WriteUniform(&constants, sizeof(constants));
                if (!uniform.Descriptor) return {};

                RHIGraphicsPipelineDesc pipeline;
                pipeline.Layout = &state.Layout;
                pipeline.Shaders = { state.VS, state.PS };
                pipeline.Rasterizer.CullMode = nri::CullMode::NONE;
                pipeline.DepthStencil.DepthTestEnable = false;
                pipeline.DepthStencil.DepthWriteEnable = false;
                pipeline.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
                pipeline.ColorAttachmentFormats = { ToNRIFormat(target->GetFormat()) };
                // Explicit straight-alpha blending matching OpenGL (SRC_ALPHA, ONE_MINUS_SRC_ALPHA, ONE, ONE_MINUS_SRC_ALPHA)
                pipeline.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
                pipeline.VertexInput.Streams = { { 0, sizeof(CanvasVertex), nri::VertexStreamStepRate::PER_VERTEX } };
                pipeline.VertexInput.Attributes = {
                    { "POSITION", 0, 0, 0, nri::Format::RG32_SFLOAT, 0 },
                    { "TEXCOORD", 0, 1, 8, nri::Format::RG32_SFLOAT, 0 },
                    { "COLOR", 0, 2, 16, nri::Format::RGBA32_SFLOAT, 0 },
                    { "COLOR", 1, 3, 32, nri::Format::RGBA32_SFLOAT, 0 },
                    { "TEXCOORD", 1, 4, 48, nri::Format::RG32_SFLOAT, 0 },
                    { "RADIUS", 0, 5, 56, nri::Format::R32_SFLOAT, 0 },
                    { "BORDER", 0, 6, 60, nri::Format::R32_SFLOAT, 0 },
                    { "ANGLERANGE", 0, 7, 64, nri::Format::RG32_SFLOAT, 0 },
                    { "TEXINDEX", 0, 8, 72, nri::Format::R32_UINT, 0 },
                    { "PRIMTYPE", 0, 9, 76, nri::Format::R32_UINT, 0 }
                };

                auto* nativePSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pipeline);
                if (!nativePSO) return {};

                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, state.Layout);
                commands.SetPipeline(nativePSO);
                descriptorPool->Bind(commands.GetNative());
                commands.SetRootDescriptor(0, uniform.Descriptor);
                commands.SetVertexBuffer(0, bufSlot->Vertices, 0, sizeof(CanvasVertex));
                commands.SetIndexBuffer(bufSlot->Indices, 0, nri::IndexType::UINT32);
                commands.BeginRendering(rendering);
                commands.SetViewport({ 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f });

                uint32_t boundTexIndex = std::numeric_limits<uint32_t>::max();
                for (const auto& batch : batches) {
                    if (batch.ScissorRect.z <= 0.0f || batch.ScissorRect.w <= 0.0f || batch.IndexCount == 0) continue;
                    const auto texIt = texSetMap.find(batch.TextureIndex);
                    if (texIt == texSetMap.end() || !texIt->second) continue;

                    commands.SetScissor({
                        static_cast<int16_t>(batch.ScissorRect.x),
                        static_cast<int16_t>(batch.ScissorRect.y),
                        static_cast<uint16_t>(batch.ScissorRect.z),
                        static_cast<uint16_t>(batch.ScissorRect.w)
                    });
                    if (boundTexIndex != batch.TextureIndex) {
                        RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texIt->second);
                        boundTexIndex = batch.TextureIndex;
                    }
                    commands.DrawIndexed(batch.IndexCount, 1, batch.IndexStart, 0, 0);
                    ++draws;
                }
                commands.EndRendering();
            } else {
                commands.BeginRendering(rendering);
                commands.EndRendering();
            }

            commands.TransitionTexture(target->GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
            if (!state.Frame.End() || !state.Frame.Submit()) return {};

            const RHICompletionToken token = state.Frame.GetCompletion();
            if (bufSlot) {
                bufSlot->LastUsedToken = token;
                bufSlot->NeedsCompletionStamp = true;
            }
            if (!batches.empty()) {
                state.DescriptorRing.StampActiveCompletion(token);
            }
            submitted = true;
            return { true, draws };
        }

        // OpenGL fallback path with matching run-length batching and straight-alpha parity
        if (!Window::HasActiveContext() || target) return {};
        struct RestoreGL {
            GLint VAO = 0, Program = 0, ArrayBuffer = 0, ActiveTexture = 0, Texture0 = 0, ActiveTexture2D = 0, Sampler0 = 0;
            GLint Viewport[4]{}, Scissor[4]{}, SrcRGB = 0, DstRGB = 0, SrcAlpha = 0, DstAlpha = 0, EqRGB = 0, EqAlpha = 0;
            GLfloat ClearColor[4]{};
            GLboolean ColorMask[4]{};
            bool Depth, Blend, ScissorEnabled, Cull, Stencil, SRGB;
            RestoreGL() {
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &VAO);
                glGetIntegerv(GL_CURRENT_PROGRAM, &Program);
                glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &ArrayBuffer);
                glGetIntegerv(GL_ACTIVE_TEXTURE, &ActiveTexture);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &ActiveTexture2D);
                glActiveTexture(GL_TEXTURE0);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &Texture0);
                glGetIntegeri_v(GL_SAMPLER_BINDING, 0, &Sampler0);
                glActiveTexture(ActiveTexture);
                glGetIntegerv(GL_VIEWPORT, Viewport);
                glGetIntegerv(GL_SCISSOR_BOX, Scissor);
                glGetIntegerv(GL_BLEND_SRC_RGB, &SrcRGB);
                glGetIntegerv(GL_BLEND_DST_RGB, &DstRGB);
                glGetIntegerv(GL_BLEND_SRC_ALPHA, &SrcAlpha);
                glGetIntegerv(GL_BLEND_DST_ALPHA, &DstAlpha);
                glGetIntegerv(GL_BLEND_EQUATION_RGB, &EqRGB);
                glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &EqAlpha);
                glGetFloatv(GL_COLOR_CLEAR_VALUE, ClearColor);
                glGetBooleanv(GL_COLOR_WRITEMASK, ColorMask);
                Depth = glIsEnabled(GL_DEPTH_TEST);
                Blend = glIsEnabled(GL_BLEND);
                ScissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
                Cull = glIsEnabled(GL_CULL_FACE);
                Stencil = glIsEnabled(GL_STENCIL_TEST);
                SRGB = glIsEnabled(GL_FRAMEBUFFER_SRGB);
            }
            ~RestoreGL() {
                glBindVertexArray(VAO);
                glUseProgram(Program);
                glBindBuffer(GL_ARRAY_BUFFER, ArrayBuffer);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, Texture0);
                glBindSampler(0, Sampler0);
                glActiveTexture(ActiveTexture);
                glBindTexture(GL_TEXTURE_2D, ActiveTexture2D);
                glViewport(Viewport[0], Viewport[1], Viewport[2], Viewport[3]);
                glScissor(Scissor[0], Scissor[1], Scissor[2], Scissor[3]);
                glBlendFuncSeparate(SrcRGB, DstRGB, SrcAlpha, DstAlpha);
                glBlendEquationSeparate(EqRGB, EqAlpha);
                glClearColor(ClearColor[0], ClearColor[1], ClearColor[2], ClearColor[3]);
                glColorMask(ColorMask[0], ColorMask[1], ColorMask[2], ColorMask[3]);
                auto restore = [](GLenum flag, bool enabled) { if (enabled) glEnable(flag); else glDisable(flag); };
                restore(GL_DEPTH_TEST, Depth);
                restore(GL_BLEND, Blend);
                restore(GL_SCISSOR_TEST, ScissorEnabled);
                restore(GL_CULL_FACE, Cull);
                restore(GL_STENCIL_TEST, Stencil);
                restore(GL_FRAMEBUFFER_SRGB, SRGB);
            }
        } restore;

        if (clearTarget) {
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        if (batches.empty()) return { true, 0 };

        auto* context = glfwGetCurrentContext();
        if (!storage || storage->Context != context) {
            auto candidate = std::make_unique<Storage>();
            candidate->Context = context;
            candidate->GLShader = std::make_unique<Shader>(CanvasShaders::Vertex, CanvasShaders::Fragment);
            if (!candidate->GLShader->GetRendererID()) return {};
            glCreateVertexArrays(1, &candidate->VAO);
            glCreateBuffers(1, &candidate->VBO);
            glCreateBuffers(1, &candidate->IBO);
            storage = std::move(candidate);
        }
        auto& state = *storage;

        std::vector<std::shared_ptr<Texture2D>> glImages{ Texture2D::GetWhiteTexture() };
        TextureSpecification specification;
        specification.FlipVertically = false;
        specification.GenerateMipmaps = false;
        for (const auto& source : images) {
            auto image = ImageTextureCache::GetGL(source, specification);
            if (!image) return {};
            glImages.push_back(std::move(image));
        }

        std::vector<u32> runtimeGLIds;
        runtimeGLIds.reserve(runtimeTargets.size());
        for (const auto& rtId : runtimeTargets) {
            const u32 glId = RuntimeRenderTargetRegistry::Get().FindGLColorRendererID(rtId);
            runtimeGLIds.push_back(glId ? glId : Texture2D::GetWhiteTexture()->GetRendererID());
        }

        glBindVertexArray(state.VAO);
        glBindBuffer(GL_ARRAY_BUFFER, state.VBO);
        glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(CanvasVertex), vertices.data(), GL_STREAM_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, state.IBO);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(uint32_t), indices.data(), GL_STREAM_DRAW);
        const GLint sizes[] = { 2, 2, 4, 4, 2, 1, 1, 2, 1, 1 };
        const size_t offsets[] = { 0, 8, 16, 32, 48, 56, 60, 64, 72, 76 };
        for (GLuint a = 0; a < 10; ++a) {
            glEnableVertexAttribArray(a);
            if (a >= 8) {
                glVertexAttribIPointer(a, 1, GL_UNSIGNED_INT, sizeof(CanvasVertex), reinterpret_cast<void*>(offsets[a]));
            } else {
                glVertexAttribPointer(a, sizes[a], GL_FLOAT, GL_FALSE, sizeof(CanvasVertex), reinterpret_cast<void*>(offsets[a]));
            }
        }

        state.GLShader->Bind();
        state.GLShader->SetFloat2("viewport", extent);
        state.GLShader->SetInt("image", 0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glEnable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBindSampler(0, 0);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glViewport(0, 0, width, height);

        uint32_t draws = 0;
        uint32_t boundTexIndex = std::numeric_limits<uint32_t>::max();
        for (const auto& batch : batches) {
            if (batch.ScissorRect.z <= 0.0f || batch.ScissorRect.w <= 0.0f || batch.IndexCount == 0) continue;
            if (boundTexIndex != batch.TextureIndex) {
                if (batch.TextureIndex & kCanvasRuntimeTargetFlag) {
                    const uint32_t rtIdx = batch.TextureIndex & ~kCanvasRuntimeTargetFlag;
                    if (rtIdx >= runtimeGLIds.size()) continue;
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, runtimeGLIds[rtIdx]);
                } else {
                    if (batch.TextureIndex >= glImages.size()) continue;
                    glImages[batch.TextureIndex]->Bind(0);
                }
                boundTexIndex = batch.TextureIndex;
            }
            glScissor(
                static_cast<int>(batch.ScissorRect.x),
                static_cast<int>(height - batch.ScissorRect.y - batch.ScissorRect.w),
                static_cast<int>(batch.ScissorRect.z),
                static_cast<int>(batch.ScissorRect.w)
            );
            glDrawElements(
                GL_TRIANGLES,
                static_cast<GLsizei>(batch.IndexCount),
                GL_UNSIGNED_INT,
                reinterpret_cast<void*>(static_cast<uintptr_t>(batch.IndexStart) * sizeof(uint32_t))
            );
            ++draws;
        }
        return { true, draws };
    }

    CanvasSubmission CanvasRenderer::Submit(const CanvasDrawData& canvas, RHITexture* target) {
        const auto batches = UICanvasPacketBuilder::BuildBatches(
            canvas.Vertices, canvas.Indices, canvas.Clips, canvas.Extent);
        return Storage::SubmitBatchedPacket(
            m_Storage,
            canvas.Extent,
            canvas.Vertices,
            canvas.Indices,
            canvas.Images,
            canvas.RuntimeTargets,
            batches,
            canvas.ClearTarget,
            canvas.ClearColor,
            target);
    }

    CanvasSubmission CanvasRenderer::Submit(const CanvasRenderPacket& packet, RHITexture* target) {
        return Storage::SubmitBatchedPacket(
            m_Storage,
            packet.Extent,
            packet.Vertices,
            packet.Indices,
            packet.Images,
            packet.RuntimeTargets,
            packet.Batches,
            packet.ClearTarget,
            packet.ClearColor,
            target);
    }

} // namespace Kite
