#pragma once

#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "ShadowPass.hpp"
#include "SkyboxAndResolvePass.hpp"
#include "VFXTranslucentPass.hpp"
#include <Kite/GIService.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/LightTextureCache.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>


namespace Kite::Passes::Detail {
    using namespace Kite::RHI;

        struct alignas(16) ForwardIndirectInstanceMaterial {
            glm::vec4 ColorPrimary{ 1.0f, 1.0f, 1.0f, 1.0f };
            glm::vec4 ColorSecondary{ 1.0f, 1.0f, 1.0f, 0.0f };
            glm::vec4 Params{ 1.0f, 3.0f, 0.5f, 0.0f };
            glm::vec4 MaterialExtra{ 0.0f, 0.0f, 0.5f, 0.0f };
        };
        static_assert(sizeof(ForwardIndirectInstanceMaterial) == 64u);

    inline constexpr uint32_t kForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

    inline bool InitForwardAreaLightLTC(RHIDevice& device, RHITexture& texture) {
        using namespace AreaLightLTCContract;
        RHITextureDesc desc;
        desc.Width = kTableDim;
        desc.Height = 2 * kTableDim;
        desc.Format = RHITextureFormat::RGBA32_FLOAT;
        desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        desc.DebugName = "AreaLightLTC";
        if (!texture.Init(desc)) return false;

        static_assert(sizeof(glm::vec4) == 4 * sizeof(float));
        static_assert(offsetof(LTCTables, LTC2) == kTableSize * sizeof(glm::vec4));
        const auto tables = BuildValidatedLTCTables();
        nri::TextureSubresourceUploadDesc data{};
        data.slices = &tables;
        data.sliceNum = 1;
        data.rowPitch = desc.Width * sizeof(glm::vec4);
        data.slicePitch = desc.Height * data.rowPitch;
        nri::TextureUploadDesc upload{};
        upload.texture = texture.GetNative();
        upload.subresources = &data;
        upload.planes = nri::PlaneBits::COLOR;
        upload.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER};
        return device.UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS;
    }

    inline void ConfigureForwardRasterAndVertexInput(RHIGraphicsPipelineDesc& gfxDesc,
                                                  CullMode cullMode,
                                                  bool reverseWinding,
                                                  nri::Format depthFormat,
                                                  uint8_t sampleCount,
                                                  bool skinned,
                                                  bool indirectArena) {
            gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
            if (cullMode == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            else if (cullMode == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
            gfxDesc.DepthStencil.DepthTestEnable = true;
            gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
            gfxDesc.SampleCount = sampleCount;
            gfxDesc.VertexInput = skinned
                ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
                : VertexLayoutContract::GetCanonicalVertexInputDesc();
            if (indirectArena) {
                gfxDesc.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
                gfxDesc.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
            }
        }

} // namespace Kite::Passes::Detail
