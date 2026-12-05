#include <Kite/RHI/RHITransientResources.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <array>
#include <cstring>

namespace Kite::RHI {
    namespace {
        struct ProbeOutput {
            std::vector<uint8_t> Pixels;
            std::vector<uint8_t> HdrStorageBytes;
            std::vector<uint8_t> DepthBytes;
            std::vector<uint8_t> SubParentBytes;
            std::vector<uint8_t> SubChildColorBytes;
            std::vector<uint8_t> SubChildDepthBytes;
            std::vector<uint32_t> Words;
            std::vector<uint32_t> StorageWords;
            uint64_t Bytes = 0;
        };

        bool CopyLinearImage(const RHIBuffer& readback, RHIBuffer& mappedBuffer, uint64_t baseOffset,
                             uint32_t rowBytes, uint32_t width, uint32_t height,
                             uint32_t rowPitch, uint32_t slicePitch, std::vector<uint8_t>& outBytes) {
            const auto* mapped = static_cast<const uint8_t*>(mappedBuffer.Map());
            if (!mapped) return false;
            outBytes.reserve(outBytes.size() + static_cast<size_t>(rowBytes) * height * 2);
            for (uint32_t i = 0; i < 2; ++i) {
                for (uint32_t y = 0; y < height; ++y) {
                    const auto* src = mapped + baseOffset + i * slicePitch + y * rowPitch;
                    outBytes.insert(outBytes.end(), src, src + rowBytes);
                }
            }
            mappedBuffer.Unmap();
            return true;
        }

        bool RunProbe(bool alias, ProbeOutput& output) {
            auto& device = RHIDevice::Get();
            const auto hdrSupport = device.GetTextureFormatSupport(ToNRIFormat(RHITextureFormat::RGBA16_FLOAT));
            const auto depthSupport = device.GetTextureFormatSupport(ToNRIFormat(RHITextureFormat::D32_FLOAT));
            const nri::FormatSupportBits hdrRequired = nri::FormatSupportBits::TEXTURE |
                nri::FormatSupportBits::COLOR_ATTACHMENT | nri::FormatSupportBits::STORAGE_TEXTURE;
            const nri::FormatSupportBits depthRequired = nri::FormatSupportBits::TEXTURE |
                nri::FormatSupportBits::DEPTH_STENCIL_ATTACHMENT;
            if ((static_cast<uint32_t>(hdrSupport) & static_cast<uint32_t>(hdrRequired)) != static_cast<uint32_t>(hdrRequired) ||
                (static_cast<uint32_t>(depthSupport) & static_cast<uint32_t>(depthRequired)) != static_cast<uint32_t>(depthRequired)) {
                return false;
            }

            auto image = RHITextureDesc::RenderTarget2D(8, 8);
            image.Usage = image.Usage | RHITextureUsage::CopySource;
            const auto buffer = RHIBufferDesc::Vertex(256);
            auto hdrStorage = RHITextureDesc::RenderTarget2D(8, 8, RHITextureFormat::RGBA16_FLOAT);
            hdrStorage.Usage = hdrStorage.Usage | RHITextureUsage::Storage | RHITextureUsage::CopySource;
            auto depthTex = RHITextureDesc::DepthStencil2D(8, 8, RHITextureFormat::D32_FLOAT);
            depthTex.Usage = depthTex.Usage | RHITextureUsage::CopySource;
            const auto storageBuf = RHIBufferDesc::Structured(64, 4, true);
            auto subParent = RHITextureDesc::RenderTarget2D(256, 256, RHITextureFormat::RGBA16_FLOAT);
            subParent.Usage = subParent.Usage | RHITextureUsage::CopySource;
            auto subChildColor = RHITextureDesc::RenderTarget2D(8, 8, RHITextureFormat::RGBA8_UNORM);
            subChildColor.Usage = subChildColor.Usage | RHITextureUsage::CopySource;
            auto subChildDepth = RHITextureDesc::DepthStencil2D(8, 8, RHITextureFormat::D32_FLOAT);
            subChildDepth.Usage = subChildDepth.Usage | RHITextureUsage::CopySource;

            const std::vector<RHITransientDesc> descs{
                image, image,
                buffer, buffer,
                hdrStorage, hdrStorage,
                depthTex, depthTex,
                storageBuf, storageBuf,
                subParent, subChildColor, subChildDepth
            };

            auto alignUp = [](uint64_t value, uint64_t alignment) {
                const uint64_t effective = alignment > 0 ? alignment : 1ull;
                const uint64_t rem = value % effective;
                return rem == 0 ? value : value + (effective - rem);
            };
            RHITransientRequirements reqParent{}, reqColor{}, reqDepth{};
            if (!RHITransientResources::QueryRequirements(subParent, reqParent) ||
                !RHITransientResources::QueryRequirements(subChildColor, reqColor) ||
                !RHITransientResources::QueryRequirements(subChildDepth, reqDepth)) {
                return false;
            }
            const uint64_t subChildDepthOffset = alignUp(reqColor.SizeBytes, reqDepth.Alignment);
            const bool canSuballocAlias =
                device.GetCapabilities().MemoryHeapTier >= 1 &&
                !reqParent.MustBeDedicated && !reqColor.MustBeDedicated && !reqDepth.MustBeDedicated &&
                reqParent.MemoryType == reqColor.MemoryType &&
                reqParent.MemoryType == reqDepth.MemoryType &&
                subChildDepthOffset <= UINT64_MAX - reqDepth.SizeBytes &&
                (subChildDepthOffset + reqDepth.SizeBytes) <= reqParent.SizeBytes;

            std::vector<RHITransientPlacement> placements(descs.size());
            if (alias) {
                placements[0] = {0, 0}; placements[1] = {0, 0};
                placements[2] = {1, 0}; placements[3] = {1, 0};
                placements[4] = {2, 0}; placements[5] = {2, 0};
                placements[6] = {3, 0}; placements[7] = {3, 0};
                placements[8] = {4, 0}; placements[9] = {4, 0};
                if (canSuballocAlias) {
                    placements[10] = {5, 0};
                    placements[11] = {5, 0};
                    placements[12] = {5, subChildDepthOffset};
                } else {
                    placements[10] = {5, 0};
                    placements[11] = {6, 0};
                    placements[12] = {7, 0};
                }
            } else {
                for (uint32_t idx = 0; idx < static_cast<uint32_t>(descs.size()); ++idx) {
                    placements[idx] = {idx, 0};
                }
            }
            RHITransientResources resources;
            if (!resources.InitPlaced(descs, placements)) return false;
            for (uint32_t idx : {4u, 5u, 8u, 9u}) {
                const auto* v = resources.Get(idx);
                if (!v || !v->UAV || !ValidateTransientView(*v)) return false;
            }
            output.Bytes = resources.GetAllocatedBytes();

            std::array<uint32_t, 128> pattern{};
            for (uint32_t i = 0; i < pattern.size(); ++i) pattern[i] = 0x12340000 + i * 17;
            RHIBuffer upload, rgbaReadback, hdrReadback, depthReadback, bufferReadback, storageReadback;
            RHIBuffer subParentReadback, subChildColorReadback, subChildDepthReadback;
            if (!upload.Init(RHIBufferDesc::Vertex(sizeof(pattern), RHIMemoryLocation::HostUpload), pattern.data())) return false;
            const auto alignments = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
            auto align = [](uint32_t n, uint32_t a) { return (n + a - 1) / a * a; };

            nri::TextureDataLayoutDesc layoutRGBA{};
            layoutRGBA.rowPitch = align(8 * 4, alignments.uploadBufferTextureRow);
            layoutRGBA.slicePitch = align(layoutRGBA.rowPitch * 8, alignments.uploadBufferTextureSlice);
            nri::TextureDataLayoutDesc layoutHDR{};
            layoutHDR.rowPitch = align(8 * 8, alignments.uploadBufferTextureRow);
            layoutHDR.slicePitch = align(layoutHDR.rowPitch * 8, alignments.uploadBufferTextureSlice);
            nri::TextureDataLayoutDesc layoutDepth{};
            layoutDepth.rowPitch = align(8 * 4, alignments.uploadBufferTextureRow);
            layoutDepth.slicePitch = align(layoutDepth.rowPitch * 8, alignments.uploadBufferTextureSlice);

            RHIBufferDesc rbDesc; rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.Size = layoutRGBA.slicePitch * 2;
            if (!rgbaReadback.Init(rbDesc)) return false;
            rbDesc.Size = layoutHDR.slicePitch * 2;
            if (!hdrReadback.Init(rbDesc)) return false;
            rbDesc.Size = layoutDepth.slicePitch * 2;
            if (!depthReadback.Init(rbDesc)) return false;
            rbDesc.Size = layoutHDR.slicePitch;
            if (!subParentReadback.Init(rbDesc)) return false;
            rbDesc.Size = layoutRGBA.slicePitch;
            if (!subChildColorReadback.Init(rbDesc)) return false;
            rbDesc.Size = layoutDepth.slicePitch;
            if (!subChildDepthReadback.Init(rbDesc)) return false;
            rbDesc.Size = sizeof(pattern);
            if (!bufferReadback.Init(rbDesc) || !storageReadback.Init(rbDesc)) return false;

            // Minimal descriptor pool + compute layout for real CmdClearStorage UAV validation.
            nri::DescriptorRangeDesc storageRange{};
            storageRange.baseRegisterIndex = 0;
            storageRange.descriptorNum = 1;
            storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
            storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
            nri::DescriptorSetDesc setDesc{};
            setDesc.ranges = &storageRange;
            setDesc.rangeNum = 1;
            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.descriptorSets = &setDesc;
            layoutDesc.descriptorSetNum = 1;
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            RHIPipelineLayout computeLayout;
            RHIDescriptorPool descriptorPool;
            if (!computeLayout.Init(layoutDesc) || !descriptorPool.Init(RHIDescriptorPoolDesc{})) return false;
            std::array<nri::DescriptorSet*, 2> uavSets{
                descriptorPool.AllocateDescriptorSet(computeLayout, 0),
                descriptorPool.AllocateDescriptorSet(computeLayout, 0)
            };
            if (!uavSets[0] || !uavSets[1]) return false;
            if (!descriptorPool.UpdateStorageTexture(uavSets[0], 0, 0, resources.Get(4)->UAV) ||
                !descriptorPool.UpdateStorageTexture(uavSets[1], 0, 0, resources.Get(5)->UAV)) {
                return false;
            }

            RHICommandBuffer commands;
            if (!commands.Init() || !commands.Begin(descriptorPool.GetNative())) return false;
            // The guard must reject activation before any previous use.
            if (alias && (resources.RecordAlias(commands, 0, 1, RHIAccess::ColorAttachment) ||
                          resources.RecordAlias(commands, 4, 5, RHIAccess::ShaderResourceStorage, RHIAccess::ShaderResourceStorage) ||
                          resources.RecordAlias(commands, 6, 7, RHIAccess::DepthStencilAttachment, RHIAccess::DepthStencilAttachment))) {
                return false;
            }
            if (!commands.KeepAlive(computeLayout.AcquireLease()) || !commands.KeepAlive(descriptorPool.AcquireLease())) return false;

            const auto& core = device.GetNRICore();
            for (uint32_t i = 0; i < 2; ++i) {
                if (i && alias) {
                    if (!resources.RecordAlias(commands, 0, 1, RHIAccess::ColorAttachment) ||
                        !resources.RecordAlias(commands, 2, 3, RHIAccess::CopyDest) ||
                        !resources.RecordAlias(commands, 4, 5, RHIAccess::CopySource, RHIAccess::ShaderResourceStorage) ||
                        !resources.RecordAlias(commands, 6, 7, RHIAccess::CopySource, RHIAccess::DepthStencilAttachment) ||
                        !resources.RecordAlias(commands, 8, 9, RHIAccess::CopySource, RHIAccess::CopyDest)) {
                        return false;
                    }
                }
                const auto* texture = resources.Get(i);
                commands.TransitionTexture(texture->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc color{}; color.descriptor = texture->RTV;
                color.loadOp = nri::LoadOp::CLEAR; color.storeOp = nri::StoreOp::STORE;
                color.clearValue.color.f = i ? nri::Color32f{0, 1, 0, 1} : nri::Color32f{1, 0, 0, 1};
                nri::RenderingDesc rendering{}; rendering.colors = &color; rendering.colorNum = 1;
                commands.BeginRendering(rendering); commands.EndRendering();
                commands.TransitionTexture(texture->Texture, RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);
                nri::TextureRegionDesc region{}; region.width = region.height = 8; region.depth = 1;
                auto dstRGBA = layoutRGBA; dstRGBA.offset = i * layoutRGBA.slicePitch;
                commands.ReadbackTextureToBuffer(*rgbaReadback.GetNative(), dstRGBA, *texture->Texture, region);

                commands.TransitionBuffer(resources.Get(i + 2)->Buffer, RHIAccess::None, RHIAccess::CopyDest);
                commands.CopyBuffer(*resources.Get(i + 2)->Buffer, 0, *upload.GetNative(), i * 256, 256);
                commands.TransitionBuffer(resources.Get(i + 2)->Buffer, RHIAccess::CopyDest, RHIAccess::CopySource);
                commands.CopyBuffer(*bufferReadback.GetNative(), i * 256, *resources.Get(i + 2)->Buffer, 0, 256);

                // HDR RGBA16_FLOAT + Storage UAV clear & readback parity
                const auto* hdrTex = resources.Get(4 + i);
                if (!commands.KeepAlive(hdrTex->Lease)) return false;
                RHIBarrierGroup hdrToUav;
                hdrToUav.AddTexture(RHITextureBarrier{hdrTex->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage,
                    RHIAccess::None, RHIAccess::ShaderResourceStorage, RHIPipelineStage::None, RHIPipelineStage::AllCommands});
                commands.PipelineBarrier(hdrToUav);
                commands.SetPipelineLayout(nri::BindPoint::COMPUTE, computeLayout);
                // BindDescriptorSet records lease ownership without forcing ShaderResource layout on a Storage UAV.
                descriptorPool.BindDescriptorSet(commands.GetNative(), 0, uavSets[i], nri::BindPoint::COMPUTE);
                nri::ClearStorageDesc clearUav{};
                clearUav.descriptor = hdrTex->UAV;
                clearUav.value.f = i ? nri::Color32f{0.5f, 3.25f, 0.125f, 1.0f} : nri::Color32f{1.5f, 0.25f, 2.75f, 1.0f};
                core.CmdClearStorage(*commands.GetNative(), clearUav);
                RHIBarrierGroup hdrToCopy;
                hdrToCopy.AddTexture(RHITextureBarrier{hdrTex->Texture, RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::CopySource,
                    RHIAccess::ShaderResourceStorage, RHIAccess::CopySource, RHIPipelineStage::AllCommands, RHIPipelineStage::Copy});
                commands.PipelineBarrier(hdrToCopy);
                auto dstHDR = layoutHDR; dstHDR.offset = i * layoutHDR.slicePitch;
                commands.ReadbackTextureToBuffer(*hdrReadback.GetNative(), dstHDR, *hdrTex->Texture, region);

                // Depth D32_FLOAT attachment clear & readback parity
                const auto* dTex = resources.Get(6 + i);
                commands.TransitionTexture(dTex->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);
                nri::AttachmentDesc depthAttach{}; depthAttach.descriptor = dTex->DSV;
                depthAttach.loadOp = nri::LoadOp::CLEAR; depthAttach.storeOp = nri::StoreOp::STORE;
                depthAttach.clearValue.depthStencil.depth = i ? 0.75f : 0.25f;
                nri::RenderingDesc depthRender{}; depthRender.depth = depthAttach;
                commands.BeginRendering(depthRender); commands.EndRendering();
                commands.TransitionTexture(dTex->Texture, RHIResourceLayout::DepthStencilWrite, RHIResourceLayout::CopySource);
                nri::TextureRegionDesc depthRegion = region; depthRegion.planes = nri::PlaneBits::DEPTH;
                auto dstDepth = layoutDepth; dstDepth.offset = i * layoutDepth.slicePitch;
                commands.ReadbackTextureToBuffer(*depthReadback.GetNative(), dstDepth, *dTex->Texture, depthRegion);

                // Structured storage buffer copy/readback parity
                commands.TransitionBuffer(resources.Get(8 + i)->Buffer, RHIAccess::None, RHIAccess::CopyDest);
                commands.CopyBuffer(*resources.Get(8 + i)->Buffer, 0, *upload.GetNative(), i * 256, 256);
                commands.TransitionBuffer(resources.Get(8 + i)->Buffer, RHIAccess::CopyDest, RHIAccess::CopySource);
                commands.CopyBuffer(*storageReadback.GetNative(), i * 256, *resources.Get(8 + i)->Buffer, 0, 256);
            }

            // Heterogeneous byte-offset sub-allocation aliasing group (res 10 -> res 11 + res 12 on Heap 5).
            {
                const auto* parentTex = resources.Get(10);
                commands.TransitionTexture(parentTex->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc parentColor{}; parentColor.descriptor = parentTex->RTV;
                parentColor.loadOp = nri::LoadOp::CLEAR; parentColor.storeOp = nri::StoreOp::STORE;
                parentColor.clearValue.color.f = nri::Color32f{0.25f, 0.5f, 0.75f, 1.0f};
                nri::RenderingDesc parentRender{}; parentRender.colors = &parentColor; parentRender.colorNum = 1;
                commands.BeginRendering(parentRender); commands.EndRendering();
                commands.TransitionTexture(parentTex->Texture, RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);
                nri::TextureRegionDesc sampleRegion{}; sampleRegion.width = sampleRegion.height = 8; sampleRegion.depth = 1;
                commands.ReadbackTextureToBuffer(*subParentReadback.GetNative(), layoutHDR, *parentTex->Texture, sampleRegion);

                if (alias && canSuballocAlias) {
                    if (!resources.RecordAlias(commands, 10, 11, RHIAccess::CopySource, RHIAccess::ColorAttachment) ||
                        !resources.RecordAlias(commands, 10, 12, RHIAccess::CopySource, RHIAccess::DepthStencilAttachment)) {
                        return false;
                    }
                }

                const auto* childColor = resources.Get(11);
                commands.TransitionTexture(childColor->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc childAttach{}; childAttach.descriptor = childColor->RTV;
                childAttach.loadOp = nri::LoadOp::CLEAR; childAttach.storeOp = nri::StoreOp::STORE;
                childAttach.clearValue.color.f = nri::Color32f{0.0f, 0.5f, 1.0f, 1.0f};
                nri::RenderingDesc childRender{}; childRender.colors = &childAttach; childRender.colorNum = 1;
                commands.BeginRendering(childRender); commands.EndRendering();
                commands.TransitionTexture(childColor->Texture, RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);
                commands.ReadbackTextureToBuffer(*subChildColorReadback.GetNative(), layoutRGBA, *childColor->Texture, sampleRegion);

                const auto* childDepth = resources.Get(12);
                commands.TransitionTexture(childDepth->Texture, RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);
                nri::AttachmentDesc depthAttach{}; depthAttach.descriptor = childDepth->DSV;
                depthAttach.loadOp = nri::LoadOp::CLEAR; depthAttach.storeOp = nri::StoreOp::STORE;
                depthAttach.clearValue.depthStencil.depth = 0.625f;
                nri::RenderingDesc depthRender{}; depthRender.depth = depthAttach;
                commands.BeginRendering(depthRender); commands.EndRendering();
                commands.TransitionTexture(childDepth->Texture, RHIResourceLayout::DepthStencilWrite, RHIResourceLayout::CopySource);
                nri::TextureRegionDesc depthSample = sampleRegion; depthSample.planes = nri::PlaneBits::DEPTH;
                commands.ReadbackTextureToBuffer(*subChildDepthReadback.GetNative(), layoutDepth, *childDepth->Texture, depthSample);
            }
            if (!commands.End() || !commands.Submit() || !device.WaitForCompletion(device.GetLastSubmittedToken())) return false;
            if (!CopyLinearImage(rgbaReadback, rgbaReadback, 0, 8 * 4, 8, 8, layoutRGBA.rowPitch, layoutRGBA.slicePitch, output.Pixels)) return false;
            for (uint32_t i = 0; i < 2; ++i) for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 8; ++x) {
                const auto* p = output.Pixels.data() + ((i * 64 + y * 8 + x) * 4);
                if (p[0] != (i ? 0 : 255) || p[1] != (i ? 255 : 0) || p[2] || p[3] != 255) return false;
            }
            if (!CopyLinearImage(hdrReadback, hdrReadback, 0, 8 * 8, 8, 8, layoutHDR.rowPitch, layoutHDR.slicePitch, output.HdrStorageBytes)) return false;
            if (!CopyLinearImage(depthReadback, depthReadback, 0, 8 * 4, 8, 8, layoutDepth.rowPitch, layoutDepth.slicePitch, output.DepthBytes)) return false;
            // Verify actual cleared depth values match 0.25f and 0.75f exactly
            for (uint32_t i = 0; i < 2; ++i) {
                const float expectedDepth = i ? 0.75f : 0.25f;
                for (uint32_t texel = 0; texel < 64; ++texel) {
                    float d = 0.0f;
                    std::memcpy(&d, output.DepthBytes.data() + (i * 64 + texel) * 4, 4);
                    if (d != expectedDepth) return false;
                }
            }
            const auto* words = static_cast<const uint32_t*>(bufferReadback.Map());
            if (!words || std::memcmp(words, pattern.data(), sizeof(pattern)) != 0) return false;
            output.Words.assign(words, words + pattern.size());
            bufferReadback.Unmap();
            const auto* storageWords = static_cast<const uint32_t*>(storageReadback.Map());
            if (!storageWords || std::memcmp(storageWords, pattern.data(), sizeof(pattern)) != 0) return false;
            output.StorageWords.assign(storageWords, storageWords + pattern.size());
            storageReadback.Unmap();

            auto readSingleSlice = [](RHIBuffer& rb, uint32_t rowBytes, uint32_t height, uint32_t rowPitch, std::vector<uint8_t>& out) {
                const auto* mapped = static_cast<const uint8_t*>(rb.Map());
                if (!mapped) return false;
                out.reserve(static_cast<size_t>(rowBytes) * height);
                for (uint32_t y = 0; y < height; ++y) {
                    const auto* src = mapped + y * rowPitch;
                    out.insert(out.end(), src, src + rowBytes);
                }
                rb.Unmap();
                return true;
            };
            if (!readSingleSlice(subParentReadback, 8 * 8, 8, layoutHDR.rowPitch, output.SubParentBytes) ||
                !readSingleSlice(subChildColorReadback, 8 * 4, 8, layoutRGBA.rowPitch, output.SubChildColorBytes) ||
                !readSingleSlice(subChildDepthReadback, 8 * 4, 8, layoutDepth.rowPitch, output.SubChildDepthBytes)) {
                return false;
            }
            for (uint32_t texel = 0; texel < 64; ++texel) {
                float d = 0.0f;
                std::memcpy(&d, output.SubChildDepthBytes.data() + texel * 4, 4);
                if (d != 0.625f) return false;
            }
            return true;
        }
    }
    RHITransientAliasingProbe RHITransientResources::ProbeAliasing() {
        auto& device = RHIDevice::Get();
        RHITransientAliasingProbe result;
        if (!device.CanSubmit()) { result.Diagnostic = "Aliasing probe requires the live render owner"; return result; }
        device.m_Capabilities.SupportsTransientResourceAliasing = false;
        const auto& capabilities = device.GetCapabilities();
        if (!capabilities.HasPlacedResourcePrimitives || !capabilities.HasResourceAliasingFeature ||
            (device.GetBackend() != RHIType::Vulkan &&
                !(device.GetBackend() == RHIType::Direct3D12 && capabilities.IsEnhancedBarriersSupported))) {
            result.Diagnostic = "Aliasing unsupported: verified global barrier path requires Vulkan or D3D12 enhanced barriers";
            return result;
        }
        const auto validationErrors = GetRHIValidationErrorCount();
        if (validationErrors) { result.Diagnostic = "Aliasing probe rejected existing validation errors"; return result; }
        ProbeOutput reference, aliased;
        if (!RunProbe(false, reference) || !device.WaitIdle() || !RunProbe(true, aliased) || !device.WaitIdle() ||
            reference.Pixels != aliased.Pixels ||
            reference.HdrStorageBytes != aliased.HdrStorageBytes ||
            reference.DepthBytes != aliased.DepthBytes ||
            reference.Words != aliased.Words ||
            reference.StorageWords != aliased.StorageWords ||
            reference.SubParentBytes != aliased.SubParentBytes ||
            reference.SubChildColorBytes != aliased.SubChildColorBytes ||
            reference.SubChildDepthBytes != aliased.SubChildDepthBytes ||
            aliased.Bytes >= reference.Bytes || GetRHIValidationErrorCount() != validationErrors) {
            result.Diagnostic = "Aliasing native parity/retirement/validation probe failed; keep unaliased allocation";
            return result;
        }
        result.Supported = true; result.UnaliasedBytes = reference.Bytes; result.AliasedBytes = aliased.Bytes;
        result.Diagnostic = "Validated RGBA8, HDR RGBA16_FLOAT, storage UAV, D32_FLOAT depth and device/storage buffer aliasing; other classes remain gated";
        device.m_Capabilities.SupportsPlacedResources = true;
        device.m_Capabilities.SupportsTransientResourceAliasing = true;
        return result;
    }
}
