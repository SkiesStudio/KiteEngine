#include "RenderContractsInternal.hpp"

namespace Kite {
    // =========================================================================
    // 1. Canonical Vertex Layout Contracts
    // =========================================================================
    namespace VertexLayoutContract {

        RHI::RHIVertexInputDesc GetCanonicalVertexInputDesc() {
            RHI::RHIVertexInputDesc desc;

            // Stream 0: Static 64-byte PBR vertex
            RHI::RHIVertexStream stream0;
            stream0.BindingSlot = 0;
            stream0.Stride = static_cast<uint16_t>(sizeof(RHI::RHIVertex3D));
            stream0.StepRate = nri::VertexStreamStepRate::PER_VERTEX;
            desc.Streams.push_back(stream0);

            // 0: Position (float3)
            RHI::RHIVertexLayoutAttribute pos;
            pos.SemanticName = "POSITION";
            pos.SemanticIndex = 0;
            pos.Location = 0;
            pos.Offset = offsetof(RHI::RHIVertex3D, Position);
            pos.Format = nri::Format::RGB32_SFLOAT;
            pos.StreamIndex = 0;
            desc.Attributes.push_back(pos);

            // 1: Normal (float3)
            RHI::RHIVertexLayoutAttribute norm;
            norm.SemanticName = "NORMAL";
            norm.SemanticIndex = 0;
            norm.Location = 1;
            norm.Offset = offsetof(RHI::RHIVertex3D, Normal);
            norm.Format = nri::Format::RGB32_SFLOAT;
            norm.StreamIndex = 0;
            desc.Attributes.push_back(norm);

            // 2: Tangent (float4)
            RHI::RHIVertexLayoutAttribute tan;
            tan.SemanticName = "TANGENT";
            tan.SemanticIndex = 0;
            tan.Location = 2;
            tan.Offset = offsetof(RHI::RHIVertex3D, Tangent);
            tan.Format = nri::Format::RGBA32_SFLOAT;
            tan.StreamIndex = 0;
            desc.Attributes.push_back(tan);

            // 3: TexCoord (float2)
            RHI::RHIVertexLayoutAttribute uv;
            uv.SemanticName = "TEXCOORD";
            uv.SemanticIndex = 0;
            uv.Location = 3;
            uv.Offset = offsetof(RHI::RHIVertex3D, TexCoord);
            uv.Format = nri::Format::RG32_SFLOAT;
            uv.StreamIndex = 0;
            desc.Attributes.push_back(uv);

            // 4: Color (float4)
            RHI::RHIVertexLayoutAttribute col;
            col.SemanticName = "COLOR";
            col.SemanticIndex = 0;
            col.Location = 4;
            col.Offset = offsetof(RHI::RHIVertex3D, Color);
            col.Format = nri::Format::RGBA32_SFLOAT;
            col.StreamIndex = 0;
            desc.Attributes.push_back(col);

            return desc;
        }

        RHI::RHIVertexInputDesc GetCanonicalSkinnedVertexInputDesc() {
            RHI::RHIVertexInputDesc desc;

            RHI::RHIVertexStream stream0;
            stream0.BindingSlot = 0;
            stream0.Stride = static_cast<uint16_t>(sizeof(RHI::RHISkinnedVertex3D));
            stream0.StepRate = nri::VertexStreamStepRate::PER_VERTEX;
            desc.Streams.push_back(stream0);

            RHI::RHIVertexLayoutAttribute pos;
            pos.SemanticName = "POSITION";
            pos.SemanticIndex = 0;
            pos.Location = 0;
            pos.Offset = offsetof(RHI::RHISkinnedVertex3D, Position);
            pos.Format = nri::Format::RGB32_SFLOAT;
            pos.StreamIndex = 0;
            desc.Attributes.push_back(pos);

            RHI::RHIVertexLayoutAttribute norm;
            norm.SemanticName = "NORMAL";
            norm.SemanticIndex = 0;
            norm.Location = 1;
            norm.Offset = offsetof(RHI::RHISkinnedVertex3D, NormalOct);
            norm.Format = nri::Format::RG16_SNORM;
            norm.StreamIndex = 0;
            desc.Attributes.push_back(norm);

            RHI::RHIVertexLayoutAttribute tan;
            tan.SemanticName = "TANGENT";
            tan.SemanticIndex = 0;
            tan.Location = 2;
            tan.Offset = offsetof(RHI::RHISkinnedVertex3D, TangentOct);
            tan.Format = nri::Format::RG16_SNORM;
            tan.StreamIndex = 0;
            desc.Attributes.push_back(tan);

            RHI::RHIVertexLayoutAttribute uv;
            uv.SemanticName = "TEXCOORD";
            uv.SemanticIndex = 0;
            uv.Location = 3;
            uv.Offset = offsetof(RHI::RHISkinnedVertex3D, TexCoord);
            uv.Format = nri::Format::RG16_SFLOAT;
            uv.StreamIndex = 0;
            desc.Attributes.push_back(uv);

            RHI::RHIVertexLayoutAttribute col;
            col.SemanticName = "COLOR";
            col.SemanticIndex = 0;
            col.Location = 4;
            col.Offset = offsetof(RHI::RHISkinnedVertex3D, Color);
            col.Format = nri::Format::RGBA8_UNORM;
            col.StreamIndex = 0;
            desc.Attributes.push_back(col);

            RHI::RHIVertexLayoutAttribute joints;
            joints.SemanticName = "BLENDINDICES";
            joints.SemanticIndex = 0;
            joints.Location = 5;
            joints.Offset = offsetof(RHI::RHISkinnedVertex3D, JointIndices);
            joints.Format = nri::Format::RGBA16_UINT;
            joints.StreamIndex = 0;
            desc.Attributes.push_back(joints);

            RHI::RHIVertexLayoutAttribute weights;
            weights.SemanticName = "BLENDWEIGHT";
            weights.SemanticIndex = 0;
            weights.Location = 6;
            weights.Offset = offsetof(RHI::RHISkinnedVertex3D, JointWeights);
            weights.Format = nri::Format::RGBA8_UNORM;
            weights.StreamIndex = 0;
            desc.Attributes.push_back(weights);

            RHI::RHIVertexLayoutAttribute uv1;
            uv1.SemanticName = "TEXCOORD";
            uv1.SemanticIndex = 1;
            uv1.Location = 7;
            uv1.Offset = offsetof(RHI::RHISkinnedVertex3D, TexCoord1);
            uv1.Format = nri::Format::RG16_SFLOAT;
            uv1.StreamIndex = 0;
            desc.Attributes.push_back(uv1);

            RHI::RHIVertexLayoutAttribute morphAux;
            morphAux.SemanticName = "TEXCOORD";
            morphAux.SemanticIndex = 2;
            morphAux.Location = 8;
            morphAux.Offset = offsetof(RHI::RHISkinnedVertex3D, MorphVertexIndexOrAux);
            morphAux.Format = nri::Format::R32_UINT;
            morphAux.StreamIndex = 0;
            desc.Attributes.push_back(morphAux);

            return desc;
        }

    } // namespace VertexLayoutContract

    // =========================================================================
    // 2. Constant Buffer Contracts
    // =========================================================================
    namespace ConstantBufferContract {

    } // namespace ConstantBufferContract

    // =========================================================================
    // 3. Texture Slot Contracts
    // =========================================================================
    namespace TextureSlotContract {

        static const TextureSlotContractInfo s_SlotTable[SlotCount] = {
            { RHI::RHITextureSlot::Albedo,         "Albedo",         "Base Color / Diffuse Reflectance",        TextureColorSpace::sRGB,   nri::Format::RGBA8_SRGB },
            { RHI::RHITextureSlot::Normal,         "Normal",         "Tangent Space Normal (+Y MikkTSpace)",    TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::Roughness,      "Roughness",      "Microfacet Roughness (Channel R)",        TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::Metallic,       "Metallic",       "Conductor / Dielectric Mask (Channel R)", TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::AO,             "AO",             "Ambient Occlusion (Channel R)",           TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::Emissive,       "Emissive",       "Self-Illumination Radiance",              TextureColorSpace::sRGB,   nri::Format::RGBA8_SRGB },
            { RHI::RHITextureSlot::Clearcoat,      "Clearcoat",      "Clearcoat Strength (R) / Gloss (G)",      TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::AnisotropyFlow, "AnisotropyFlow", "Anisotropy Direction Flow (RG)",          TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::DetailNormal,   "DetailNormal",   "Secondary Detail Normal Perturbation",    TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::DetailMask,     "DetailMask",     "Secondary Detail Blend Mask",             TextureColorSpace::Linear, nri::Format::RGBA8_UNORM },
            { RHI::RHITextureSlot::Height,         "Height",         "Normalized Height / Displacement (R)",    TextureColorSpace::Linear, nri::Format::RGBA8_UNORM }
        };

        const TextureSlotContractInfo& GetSlotInfo(RHI::RHITextureSlot slot) {
            uint32_t idx = static_cast<uint32_t>(slot);
            if (idx >= SlotCount) idx = 0;
            return s_SlotTable[idx];
        }

        bool IsSRGBSlot(RHI::RHITextureSlot slot) {
            return GetSlotInfo(slot).ColorSpace == TextureColorSpace::sRGB;
        }

        std::string_view GetSlotName(RHI::RHITextureSlot slot) {
            return GetSlotInfo(slot).Name;
        }

    } // namespace TextureSlotContract

    // =========================================================================
    // 5. Depth, Clip and Coordinate System Contracts
    // =========================================================================
    namespace DepthClipContract {

        void GetDepthRange(RendererBackendType /*backend*/, float& outNearZ, float& outFarZ) {
            outNearZ = 1.0f;
            outFarZ = 0.0f;
        }

        nri::CompareOp GetDefaultDepthCompareOp() {
            return nri::CompareOp::GREATER;
        }

    } // namespace DepthClipContract

    // =========================================================================
    // 6. Surface Mode, Blending and Culling Contracts
    // =========================================================================
    namespace SurfaceBlendContract {

        RHI::RHIBlendAttachmentDesc GetBlendAttachmentDesc(SurfaceType surface) {
            switch (surface) {
                case SurfaceType::Opaque:
                case SurfaceType::Cutout:
                    return RHI::RHIBlendAttachmentDesc::Opaque();

                case SurfaceType::Transparent:
                    return RHI::RHIBlendAttachmentDesc::AlphaBlend();

                case SurfaceType::Additive:
                    return RHI::RHIBlendAttachmentDesc::Additive();

                default:
                    return RHI::RHIBlendAttachmentDesc::Opaque();
            }
        }

        RHI::RHIDepthStencilDesc GetDepthStencilDesc(SurfaceType surface, bool depthWriteOverride) {
            RHI::RHIDepthStencilDesc desc;
            desc.DepthTestEnable = true;
            desc.DepthCompareOp = nri::CompareOp::GREATER;
            desc.DepthBoundsTest = false;
            desc.StencilEnable = false;
            desc.DepthStencilFormat = nri::Format::D32_SFLOAT;

            // Only Opaque and Cutout write depth; Transparent and Additive do not
            if (surface == SurfaceType::Transparent || surface == SurfaceType::Additive) {
                desc.DepthWriteEnable = false;
            } else {
                desc.DepthWriteEnable = depthWriteOverride;
            }

            return desc;
        }

        RHI::RHIRasterizerDesc GetRasterizerDesc(CullMode cull, bool wireframe) {
            RHI::RHIRasterizerDesc desc;
            desc.FillMode = wireframe ? nri::FillMode::WIREFRAME : nri::FillMode::SOLID;
            desc.FrontCounterClockwise = DepthClipContract::FrontCounterClockwise;
            desc.DepthClamp = false;
            desc.LineSmoothing = false;
            desc.ConservativeRaster = false;

            switch (cull) {
                case CullMode::Back:
                    desc.CullMode = nri::CullMode::BACK;
                    break;
                case CullMode::Front:
                    desc.CullMode = nri::CullMode::FRONT;
                    break;
                case CullMode::None:
                    desc.CullMode = nri::CullMode::NONE;
                    break;
                default:
                    desc.CullMode = nri::CullMode::BACK;
                    break;
            }

            return desc;
        }

    } // namespace SurfaceBlendContract

    // =========================================================================
    // 7. Capability and Fallback Reporting Contract
    // =========================================================================
    namespace CapabilityContract {

        bool ValidateMaterialCompatibility(RendererBackendType /*backend*/, const Material& /*material*/, std::string& outDiagnostic) {
            outDiagnostic.clear();
            return true;
        }

    } // namespace CapabilityContract

    // =========================================================================
    // 8. Occlusion and Shading Separation Contracts (M15-U4)
    // =========================================================================
    namespace OcclusionContract {

        bool IsSeparateIndirectTargetRequired(DataflowMode mode) {
            // Under PreLightingSeparated forward shading, the forward pixel shader scales
            // ambient in GPU registers before accumulating with direct light and emissive.
            // A separate physical render target is NOT required.
            if (mode == DataflowMode::PreLightingSeparated) {
                return false;
            }
            // Under deferred post-lighting compositing, a separate indirect target is required
            // to avoid multiplying the direct and emissive terms by ambient occlusion.
            return true;
        }

        std::string_view GetIndirectTargetDecisionRationale() {
            return "DECISION: A separate physical indirect render target is NOT required for forward shading under the pre-lighting occlusion contract. "
                   "Evaluating ambient occlusion prior to or within forward shading allows in-place register modulation (Color = Ambient * AO + Direct + Emissive), "
                   "saving 16-36 MB of VRAM (RGBA16_FLOAT) and eliminating Multiple Render Target (MRT) write bandwidth and fullscreen composite blits. "
                   "Auxiliary indirect targets remain available optionally for decoupled diagnostics and debug readback.";
        }

        // =====================================================================
        // M15-U4-C: Half-Resolution, Bilateral Reconstruction & Depth Edge Protection
        // =====================================================================
        Resolution2D ComputeHalfResolution(uint32_t fullWidth, uint32_t fullHeight) {
            return Resolution2D{
                std::max(1u, fullWidth >> 1),
                std::max(1u, fullHeight >> 1)
            };
        }

    } // namespace OcclusionContract

    // =========================================================================
    // 9. Hi-Z Depth Pyramid Contracts (M15-U5-A)
    // =========================================================================
    namespace HiZContract {

        uint32_t ComputeUsefulLevelCount(uint32_t fullWidth, uint32_t fullHeight) {
            return RHI::RHIViewTargets::ComputeUsefulHiZLevelCount(fullWidth, fullHeight);
        }

        uint32_t ComputeAllocatedLevelCount(uint32_t fullWidth, uint32_t fullHeight) {
            return RHI::RHIViewTargets::ComputeAllocatedHiZLevelCount(fullWidth, fullHeight);
        }

        PyramidExtent ComputeLevelExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level) {
            if (fullWidth == 0 || fullHeight == 0 || level >= MaxLevels) return {};
            return PyramidExtent{
                std::max(1u, fullWidth >> level),
                std::max(1u, fullHeight >> level)
            };
        }

    } // namespace HiZContract

    // =========================================================================
    // Reflection Capture Contract (M15-U5-B)
    // =========================================================================
} // namespace Kite
