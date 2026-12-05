#pragma once

#include <Kite/GPUClusterCuller.hpp>
#include "Passes/HiZGenerationPass.hpp"
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>


namespace Kite::Detail {

        struct alignas(16) ClusterPushConstants {
            uint32_t Phase = 0u;
            uint32_t MaxBlocks = 1u;
            uint32_t MaxEmitBlocks = 1u;
            uint32_t ModeFlags = 0u;
            uint32_t Pad[4]{};
        };
        static_assert(sizeof(ClusterPushConstants) == 32);

        inline uint32_t FloatAsBits(float v) {
            uint32_t b = 0u;
            std::memcpy(&b, &v, sizeof(b));
            return b;
        }

        inline uint32_t ExtractMeshletFlags(const GPUMeshletDescriptor& ml) {
            return FloatAsBits(ml.ConeAxisAndFlags.w);
        }

        inline bool UploadSingleFloatTex1x1(RHI::RHITexture& tex, float value) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.IsNativeReady() || !tex.IsValid()) return false;
            const uint32_t rowAlign = std::max<uint32_t>(
                1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
            const uint32_t rowPitch = (4u + rowAlign - 1u) & ~(rowAlign - 1u);

            RHI::RHIBuffer uploadBuf;
            RHI::RHIBufferDesc bufDesc{};
            bufDesc.Size = rowPitch;
            bufDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
            bufDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
            bufDesc.DebugName = "FailOpenHiZUpload";
            std::vector<uint8_t> bytes(rowPitch, 0u);
            std::memcpy(bytes.data(), &value, sizeof(value));
            if (!uploadBuf.Init(bufDesc, bytes.data())) return false;

            RHI::RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin()) return false;
            nri::TextureRegionDesc region{};
            region.width = 1;
            region.height = 1;
            region.depth = 1;
            nri::TextureDataLayoutDesc layout{};
            layout.rowPitch = rowPitch;
            layout.slicePitch = rowPitch;
            cmd.UploadBufferToTexture(*tex.GetNative(), region, *uploadBuf.GetNative(), layout);
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopyDest, RHI::RHIResourceLayout::ShaderResource);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            return true;
        }

        inline bool CPUFrustumTestAABB(const glm::mat4& viewProj, const glm::mat4& model, const glm::vec3& bMin, const glm::vec3& bMax) {
            if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) return true;
            const glm::mat4 clipM = viewProj * model;
            std::array<glm::vec4, 8> clips{};
            for (uint32_t i = 0u; i < 8u; ++i) {
                clips[i] = clipM * glm::vec4((i & 1u) ? bMax.x : bMin.x,
                                             (i & 2u) ? bMax.y : bMin.y,
                                             (i & 4u) ? bMax.z : bMin.z,
                                             1.0f);
                for (int c = 0; c < 4; ++c) {
                    if (!std::isfinite(clips[i][c])) return true;
                }
            }
            for (int plane = 0; plane < 6; ++plane) {
                bool outside = true;
                for (const auto& p : clips) {
                    const float v = (plane == 0) ? (p.x + p.w) :
                                    (plane == 1) ? (p.w - p.x) :
                                    (plane == 2) ? (p.y + p.w) :
                                    (plane == 3) ? (p.w - p.y) :
                                    (plane == 4) ? p.z : (p.w - p.z);
                    if (v >= 0.0f) {
                        outside = false;
                        break;
                    }
                }
                if (outside) return false;
            }
            return true;
        }

        inline glm::mat4 ReconstructMat4(const glm::vec4& c0, const glm::vec4& c1, const glm::vec4& c2, const glm::vec4& c3) {
            glm::mat4 m(1.0f);
            m[0] = c0; m[1] = c1; m[2] = c2; m[3] = c3;
            return m;
        }

} // namespace Kite::Detail
