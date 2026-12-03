#include <Kite/CanvasRenderer.hpp>
#include <Kite/CanvasRenderPacket.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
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
        RHIFrameContext Frame;
        RHIPipelineLayout Layout;
        RHISampler Sampler;
        RHIShaderBytecode VS, PS;
        std::vector<BufferSlot> BufferRing;
        size_t ActiveBufferSlot = 0;
        RHIDescriptorRing DescriptorRing;
        std::vector<std::shared_ptr<RHITexture>> Images;

        ~Storage() = default;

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
            LoadedShaderSource loadedShader;
            std::string loadError;
            if (!RHIShaderLibrary::Get().LoadShader("Canvas2D.hlsl", loadedShader, &loadError)) {
                KITE_CORE_ERROR("CanvasRenderer: Failed to load Canvas2D.hlsl: {0}", loadError);
                return false;
            }
            shader.Source = std::move(loadedShader.Source);
            shader.SourcePath = loadedShader.VirtualPath;
            shader.IncludeDirs = std::move(loadedShader.IncludeDirs);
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

        return {};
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
