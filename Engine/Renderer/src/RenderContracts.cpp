#include <glm/gtc/packing.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/Material.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <bit>
#include <cmath>
#include <algorithm>
#include <limits>
#include <unordered_set>

namespace Kite {

    namespace {
        void FilterCaptureDecals(
            const std::vector<RenderDecalVolume>& sourceDecals,
            bool includeEditorOverlays,
            std::vector<RenderDecalVolume>& outDecals) {
            if (sourceDecals.empty()) {
                return;
            }
            outDecals.reserve(sourceDecals.size());
            for (const auto& decal : sourceDecals) {
                if (decal.EditorOnly && !includeEditorOverlays) {
                    continue;
                }
                outDecals.push_back(decal);
            }
        }

        void FilterCaptureSkins(
            const std::vector<RenderSkinInstance>& sourceSkins,
            const std::unordered_set<uint64_t>& excludedIds,
            UUID excludedStableUUID,
            bool includeOpaqueAndCutout,
            bool includeTransparent,
            std::vector<RenderSkinInstance>& outSkins) {
            const uint8_t allowedMask =
                (includeOpaqueAndCutout ? RenderSkinInstance::kSurfaceMaskOpaqueCutout : 0u) |
                (includeTransparent ? RenderSkinInstance::kSurfaceMaskTransparent : 0u);
            if (allowedMask == 0u || sourceSkins.empty()) {
                return;
            }
            outSkins.reserve(sourceSkins.size());
            for (const auto& skin : sourceSkins) {
                if (!skin.Visible) {
                    continue;
                }
                if (excludedStableUUID != UUID(0) && skin.StableUUID == excludedStableUUID) {
                    continue;
                }
                if (skin.EntityID != 0u && excludedIds.count(static_cast<uint64_t>(skin.EntityID)) > 0u) {
                    continue;
                }
                uint8_t presentMask = 0u;
                if (skin.SubmeshMaterials.empty()) {
                    presentMask = RenderSkinInstance::kSurfaceMaskOpaqueCutout;
                } else {
                    for (const auto& subMat : skin.SubmeshMaterials) {
                        const ResolvedSurface surface = MaterialResolver::Resolve(subMat);
                        const bool isTransp =
                            (surface.Surface == SurfaceType::Transparent || surface.Surface == SurfaceType::Additive);
                        presentMask |= isTransp
                            ? RenderSkinInstance::kSurfaceMaskTransparent
                            : RenderSkinInstance::kSurfaceMaskOpaqueCutout;
                    }
                }
                const uint8_t effectiveMask = static_cast<uint8_t>(skin.CaptureSurfaceMask & allowedMask & presentMask);
                if (effectiveMask == 0u) {
                    continue;
                }
                RenderSkinInstance filteredSkin = skin;
                filteredSkin.CaptureSurfaceMask = effectiveMask;
                outSkins.push_back(std::move(filteredSkin));
            }
        }
    }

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
            { RHI::RHITextureSlot::DetailMask,     "DetailMask",     "Secondary Detail Blend Mask",             TextureColorSpace::Linear, nri::Format::RGBA8_UNORM }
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
    namespace ReflectionCaptureContract {
        namespace {
            bool IsFiniteVec3(const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }

            void SetReason(std::string* outReason, const char* msg) {
                if (outReason) {
                    *outReason = msg;
                }
            }
        } // namespace

        CubeFaceBasis GetCubeFaceBasis(uint32_t faceIndex) {
            CubeFaceBasis basis;
            basis.FaceIndex = faceIndex;
            basis.FlipHorizontalForCubemapCopy = true;
            switch (faceIndex) {
                case 0u: // +X
                    basis.Forward = { 1.0f, 0.0f, 0.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 0.0f, 0.0f, -1.0f };
                    break;
                case 1u: // -X
                    basis.Forward = { -1.0f, 0.0f, 0.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 0.0f, 0.0f, 1.0f };
                    break;
                case 2u: // +Y
                    basis.Forward = { 0.0f, 1.0f, 0.0f };
                    basis.Up = { 0.0f, 0.0f, -1.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 3u: // -Y
                    basis.Forward = { 0.0f, -1.0f, 0.0f };
                    basis.Up = { 0.0f, 0.0f, 1.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 4u: // +Z
                    basis.Forward = { 0.0f, 0.0f, 1.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 5u: // -Z
                    basis.Forward = { 0.0f, 0.0f, -1.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { -1.0f, 0.0f, 0.0f };
                    break;
                default:
                    basis.Forward = glm::vec3(0.0f);
                    basis.Up = glm::vec3(0.0f);
                    basis.Right = glm::vec3(0.0f);
                    basis.FlipHorizontalForCubemapCopy = false;
                    break;
            }
            return basis;
        }

        bool ValidateCubeFaceBasis(const CubeFaceBasis& basis, std::string* outReason) {
            if (basis.FaceIndex >= FaceCount) {
                SetReason(outReason, "cube face index out of range [0, 5]");
                return false;
            }
            if (!IsFiniteVec3(basis.Forward) || !IsFiniteVec3(basis.Up) || !IsFiniteVec3(basis.Right)) {
                SetReason(outReason, "cube face basis contains non-finite vector components");
                return false;
            }
            const float fLen = glm::length(basis.Forward);
            const float uLen = glm::length(basis.Up);
            const float rLen = glm::length(basis.Right);
            if (std::abs(fLen - 1.0f) > 1e-4f || std::abs(uLen - 1.0f) > 1e-4f || std::abs(rLen - 1.0f) > 1e-4f) {
                SetReason(outReason, "cube face basis vectors must have unit length");
                return false;
            }
            if (std::abs(glm::dot(basis.Forward, basis.Up)) > 1e-4f ||
                std::abs(glm::dot(basis.Forward, basis.Right)) > 1e-4f ||
                std::abs(glm::dot(basis.Up, basis.Right)) > 1e-4f) {
                SetReason(outReason, "cube face basis vectors must be mutually orthogonal");
                return false;
            }
            // D3D12/Vulkan TextureCube faces use a left-handed tangent frame: Right == Up x Forward.
            // Rasterization uses right-handed lookAtRH (+X_cam = Forward x Up = -Right), so
            // FlipHorizontalForCubemapCopy must be enabled to align captured faces into TextureCube.
            const glm::vec3 expectedCubemapRight = glm::cross(basis.Up, basis.Forward);
            if (glm::dot(expectedCubemapRight, basis.Right) <= 0.999f) {
                SetReason(outReason, "cube face right vector does not match left-handed cubemap tangent (Up x Forward)");
                return false;
            }
            if (!basis.FlipHorizontalForCubemapCopy) {
                SetReason(outReason, "right-handed cubemap capture requires FlipHorizontalForCubemapCopy");
                return false;
            }
            const CubeFaceBasis canonical = GetCubeFaceBasis(basis.FaceIndex);
            if (glm::dot(basis.Forward, canonical.Forward) < 0.9999f ||
                glm::dot(basis.Up, canonical.Up) < 0.9999f ||
                glm::dot(basis.Right, canonical.Right) < 0.9999f) {
                SetReason(outReason, "cube face basis does not match canonical TextureCube face orientation");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        bool ValidateCapturePolicy(const ReflectionCapturePolicy& policy, std::string* outReason) {
            if (policy.SampleCount != 1u) {
                SetReason(outReason, "reflection capture target must be single-sample (SampleCount == 1)");
                return false;
            }
            if (policy.ColorFormat != nri::Format::RGBA16_SFLOAT) {
                SetReason(outReason, "reflection capture color target must be linear HDR RGBA16_FLOAT");
                return false;
            }
            if (policy.DepthFormat != nri::Format::D32_SFLOAT) {
                SetReason(outReason, "reflection capture depth target must be D32_FLOAT");
                return false;
            }
            const bool isPowerOfTwo = (policy.Resolution != 0u) && ((policy.Resolution & (policy.Resolution - 1u)) == 0u);
            if (policy.Resolution < MinResolution || policy.Resolution > MaxResolution || !isPowerOfTwo) {
                SetReason(outReason, "reflection capture resolution must be a power of two in [16, 1024]");
                return false;
            }
            if (!std::isfinite(policy.NearPlane) || !std::isfinite(policy.FarPlane) ||
                policy.NearPlane < MinNearPlane || policy.FarPlane <= policy.NearPlane) {
                SetReason(outReason, "reflection capture clip planes must satisfy 0.01 <= NearPlane < FarPlane");
                return false;
            }
            if (policy.AllowSSR || policy.AllowProbeSampling) {
                SetReason(outReason, "reflection capture must isolate SSR and recursive reflection probe sampling");
                return false;
            }
            if (!policy.IsolateMainViewTAA) {
                SetReason(outReason, "reflection capture must isolate main-view TAA history");
                return false;
            }
            if (policy.IncludeEditorOverlays) {
                SetReason(outReason, "reflection capture must exclude Editor overlays, wireframes, and debug lines");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        PerspectiveCamera BuildCubeFaceCamera(
            const glm::vec3& probePosition,
            uint32_t faceIndex,
            float nearPlane,
            float farPlane) {
            const CubeFaceBasis basis = GetCubeFaceBasis(faceIndex < FaceCount ? faceIndex : 0u);
            const float safeNear = std::isfinite(nearPlane) ? std::max(nearPlane, MinNearPlane) : 0.1f;
            const float safeFar = (std::isfinite(farPlane) && farPlane > safeNear) ? farPlane : (safeNear + 100.0f);
            PerspectiveCamera cam(FaceFovDegrees, FaceAspectRatio, safeNear, safeFar);
            const glm::mat4 view = glm::lookAtRH(probePosition, probePosition + basis.Forward, basis.Up);
            cam.SetViewMatrix(view, probePosition);
            return cam;
        }

        SceneRenderSettings SanitizeCaptureSettings(
            const SceneRenderSettings& mainSettings,
            const ReflectionCapturePolicy& policy) {
            SceneRenderSettings out = mainSettings;
            out.MSAASamples = 1u;
            out.EnableToneMapping = false;
            out.ToneMappingMode = 3; // Linear bypass (shaders also observe capture linear HDR mode)
            out.UsePhysicalCameraExposure = false;
            out.ColorLUTIntensity = 0.0f;
            out.EnableDepthOfField = false;
            out.EnableMotionBlur = false;
            out.EnableFXAA = false;
            out.EnableBloom = false;
            out.EnableAutoExposure = false;
            out.EnableTAA = false;
            out.EnableSSR = policy.AllowSSR;
            out.EnablePlanarReflections = false;
            out.EnableSubsurfaceScattering = false;
            out.EnableGTAO = false;
            out.EnableContactShadows = false;
            out.EnableVolumetricFog = false;
            out.EnableDDGI = false;
            out.HiZVisualizationLevel = -1;
            out.Wireframe = policy.IncludeEditorOverlays ? mainSettings.Wireframe : false;
            out.ShowPhysicsDebug = policy.IncludeEditorOverlays ? mainSettings.ShowPhysicsDebug : false;
            out.EnableSkybox = policy.IncludeSkybox && mainSettings.EnableSkybox;
            out.EnableParticles = policy.IncludeParticles && mainSettings.EnableParticles;
            out.EnableShadows = policy.IncludeSelectedShadows && mainSettings.EnableShadows;
            return out;
        }

        RenderWorld FilterCaptureWorld(
            const RenderWorld& sourceWorld,
            const ReflectionCapturePolicy& policy) {
            RenderWorld out;
            out.Camera = sourceWorld.Camera;
            out.DirectionalLight = sourceWorld.DirectionalLight;
            out.AdditionalDirectionalLights = sourceWorld.AdditionalDirectionalLights;
            out.PointLights = sourceWorld.PointLights;
            out.SpotLights = sourceWorld.SpotLights;
            out.RectLights = sourceWorld.RectLights;
            out.Skybox = sourceWorld.Skybox;
            out.Skybox.Enabled = policy.IncludeSkybox && sourceWorld.Skybox.Enabled;
            out.EntityToStableUUID = sourceWorld.EntityToStableUUID;
            out.SceneRevision = sourceWorld.SceneRevision;
            out.ViewSceneRevision = sourceWorld.ViewSceneRevision;
            out.SceneInstanceID = sourceWorld.SceneInstanceID;
            out.SceneLifetimeEpoch = sourceWorld.SceneLifetimeEpoch;
            out.TotalEntities = sourceWorld.TotalEntities;

            if (!policy.AllowProbeSampling) {
                out.ReflectionProbes.clear();
            } else {
                out.ReflectionProbes = sourceWorld.ReflectionProbes;
            }
            auto copyFilteredVFX = [&](bool includeAllParticles) {
                for (const auto& batch : sourceWorld.VFX.Batches) {
                    if (!includeAllParticles && !batch.IncludeInReflectionCaptures) continue;
                    RenderVFXEmitterBatch dst = batch;
                    dst.ParticleOffset = static_cast<uint32_t>(out.VFX.Particles.size());
                    if (batch.ParticleOffset < sourceWorld.VFX.Particles.size()) {
                        const uint32_t avail = static_cast<uint32_t>(sourceWorld.VFX.Particles.size() - batch.ParticleOffset);
                        const uint32_t copyCount = std::min(batch.ParticleCount, avail);
                        out.VFX.Particles.insert(
                            out.VFX.Particles.end(),
                            sourceWorld.VFX.Particles.begin() + batch.ParticleOffset,
                            sourceWorld.VFX.Particles.begin() + batch.ParticleOffset + copyCount);
                        dst.ParticleCount = copyCount;
                    } else {
                        dst.ParticleCount = 0;
                    }
                    if (batch.HeaderIndex < sourceWorld.VFX.EmitterHeaders.size()) {
                        dst.HeaderIndex = static_cast<uint32_t>(out.VFX.EmitterHeaders.size());
                        out.VFX.EmitterHeaders.push_back(sourceWorld.VFX.EmitterHeaders[batch.HeaderIndex]);
                    }
                    out.VFX.Batches.push_back(std::move(dst));
                }
            };
            copyFilteredVFX(policy.IncludeParticles);
            if (policy.IncludeEditorOverlays) {
                out.DebugLines = sourceWorld.DebugLines;
            }

            if (!(policy.IncludeSelectedShadows && policy.IncludeDirectionalShadows)) {
                if (out.DirectionalLight.has_value()) {
                    out.DirectionalLight->CastsShadows = false;
                }
                for (auto& dl : out.AdditionalDirectionalLights) {
                    dl.CastsShadows = false;
                }
            }
            if (!(policy.IncludeSelectedShadows && policy.IncludeLocalShadows)) {
                for (auto& pl : out.PointLights) {
                    pl.Shadows.CastShadows = false;
                }
                for (auto& sl : out.SpotLights) {
                    sl.Shadows.CastShadows = false;
                }
            }

            std::unordered_set<uint64_t> excludedIds;
            if (policy.ExcludeEntityID != 0u) {
                excludedIds.insert(policy.ExcludeEntityID);
            }
            for (uint64_t id : policy.AdditionalExcludedEntityIDs) {
                if (id != 0u) {
                    excludedIds.insert(id);
                }
            }

            FilterCaptureSkins(
                sourceWorld.Skins, excludedIds, UUID(0),
                policy.IncludeOpaqueAndCutout, policy.IncludeTransparent, out.Skins);

            out.Meshes.reserve(sourceWorld.Meshes.size());
            out.MeshTable = sourceWorld.MeshTable;
            out.MaterialTable = sourceWorld.MaterialTable;
            out.SubmeshMaterialIndices = sourceWorld.SubmeshMaterialIndices;
            for (const auto& mesh : sourceWorld.Meshes) {
                if (mesh.EntityID != 0u && excludedIds.count(static_cast<uint64_t>(mesh.EntityID)) > 0u) {
                    continue;
                }
                const ResolvedSurface surface = MaterialResolver::Resolve(sourceWorld.GetMaterialRecord(mesh));
                const bool isTransparent =
                    (surface.Surface == SurfaceType::Transparent || surface.Surface == SurfaceType::Additive);
                if (isTransparent && !policy.IncludeTransparent) {
                    continue;
                }
                if (!isTransparent && !policy.IncludeOpaqueAndCutout) {
                    continue;
                }
                out.Meshes.push_back(mesh);
            }
            FilterCaptureDecals(sourceWorld.Decals, policy.IncludeEditorOverlays, out.Decals);

            return out;
        }

        uint32_t ComputePrefilterMipCount(uint32_t resolution) {
            if (resolution == 0u) {
                return 0u;
            }
            uint32_t chainDepth = 0u;
            for (uint32_t dim = resolution; dim > 0u; dim >>= 1u) {
                ++chainDepth;
            }
            return std::min(MaxPrefilterMipCount, std::max(1u, chainDepth));
        }

        float ComputePrefilterRoughness(uint32_t mip, uint32_t mipCount) {
            if (mipCount <= 1u || mip == 0u) {
                return 0.0f;
            }
            const uint32_t clampedMip = std::min(mip, mipCount - 1u);
            return std::clamp(
                static_cast<float>(clampedMip) / static_cast<float>(mipCount - 1u),
                0.0f, 1.0f);
        }

        bool ValidatePrefilterPolicy(const ReflectionPrefilterPolicy& policy, std::string* outReason) {
            if (policy.ColorFormat != nri::Format::RGBA16_SFLOAT) {
                SetReason(outReason, "reflection prefilter cubemap must use linear HDR RGBA16_FLOAT");
                return false;
            }
            const bool isPowerOfTwo = (policy.Resolution != 0u) && ((policy.Resolution & (policy.Resolution - 1u)) == 0u);
            if (policy.Resolution < MinResolution || policy.Resolution > MaxResolution || !isPowerOfTwo) {
                SetReason(outReason, "reflection prefilter resolution must be a power of two in [16, 1024]");
                return false;
            }
            uint32_t fullChainDepth = 0u;
            for (uint32_t dim = policy.Resolution; dim > 0u; dim >>= 1u) {
                ++fullChainDepth;
            }
            const uint32_t maxAllowedMips = std::min(MaxPrefilterMipCount, fullChainDepth);
            if (policy.MipCount == 0u || policy.MipCount > maxAllowedMips) {
                SetReason(outReason, "reflection prefilter mip count exceeds allowed [1, 5] cube chain");
                return false;
            }
            if (policy.SampleCount < MinPrefilterSampleCount || policy.SampleCount > MaxPrefilterSampleCount) {
                SetReason(outReason, "reflection prefilter sample count out of bounds [16, 1024]");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        uint64_t EstimateCubemapTextureBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat) {
            if (resolution == 0u || mipCount == 0u) {
                return 0ull;
            }
            const uint64_t bytesPerTexel = (colorFormat == nri::Format::RGBA32_SFLOAT) ? 16ull : 8ull;
            uint64_t totalTexelsPerFace = 0ull;
            uint32_t dim = resolution;
            for (uint32_t mip = 0u; mip < mipCount; ++mip) {
                totalTexelsPerFace += static_cast<uint64_t>(dim) * dim;
                dim = std::max(1u, dim >> 1u);
            }
            return totalTexelsPerFace * FaceCount * bytesPerTexel;
        }

        uint64_t EstimateDynamicProbeCacheBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat) {
            // Each dynamic probe generation owns both its raw source cubemap and its GGX prefiltered cubemap.
            return 2ull * EstimateCubemapTextureBytes(resolution, mipCount, colorFormat);
        }

        uint32_t ComputeOctahedralMip0Size(uint32_t cubeResolution) {
            const bool isPOT = (cubeResolution != 0u) && ((cubeResolution & (cubeResolution - 1u)) == 0u);
            if (!isPOT || cubeResolution > (MaxResolution * 2u)) {
                return 0u;
            }
            const uint32_t octSize = cubeResolution * 2u;
            return octSize >= MinOctahedralMipSize ? octSize : 0u;
        }

        uint32_t ComputeOctahedralMipCount(uint32_t octMip0FullSize, uint32_t requestedMaxMips) {
            const bool isPOT = (octMip0FullSize != 0u) && ((octMip0FullSize & (octMip0FullSize - 1u)) == 0u);
            if (!isPOT || octMip0FullSize < MinOctahedralMipSize || requestedMaxMips == 0u) {
                return 0u;
            }
            uint32_t usableMips = 0u;
            for (uint32_t dim = octMip0FullSize; dim >= MinOctahedralMipSize; dim >>= 1u) {
                ++usableMips;
            }
            return std::min({ usableMips, requestedMaxMips, MaxPrefilterMipCount });
        }

        uint64_t EstimateOctahedralTextureBytes(
            uint32_t octMip0FullSize,
            uint32_t mipCount,
            nri::Format colorFormat) {
            if (octMip0FullSize < MinOctahedralMipSize || mipCount == 0u) {
                return 0ull;
            }
            const uint64_t bytesPerTexel = (colorFormat == nri::Format::RGBA32_SFLOAT) ? 16ull : 8ull;
            uint64_t totalTexels = 0ull;
            uint32_t dim = octMip0FullSize;
            for (uint32_t mip = 0u; mip < mipCount; ++mip) {
                totalTexels += static_cast<uint64_t>(dim) * dim;
                dim = std::max(MinOctahedralMipSize, dim >> 1u);
            }
            return totalTexels * bytesPerTexel;
        }

        uint64_t EstimateOctahedralProbeCacheBytes(
            uint32_t cubeResolution,
            uint32_t cubeMipCount,
            nri::Format colorFormat) {
            const uint32_t octMip0 = ComputeOctahedralMip0Size(cubeResolution);
            const uint32_t octMips = ComputeOctahedralMipCount(octMip0, cubeMipCount);
            return EstimateOctahedralTextureBytes(octMip0, octMips, colorFormat);
        }

        ReflectionProbeStorageMode ResolveProbeEffectiveStorageMode(
            const RenderBackendPolicy& backendPolicy,
            const SceneRenderSettings& settings,
            const RenderReflectionProbe& probe,
            std::string* outFallbackReason) {
            if (outFallbackReason) outFallbackReason->clear();
            const bool backendSupportsOct = backendPolicy.Supports(BackendFeature::OctahedralProbes);
            const bool requestedOct =
                (settings.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral) ||
                (settings.ProbeStorageMode == ReflectionProbeStorageMode::Auto &&
                 probe.StorageMode == ReflectionProbeStorageMode::Octahedral);

            if (!backendSupportsOct) {
                if (outFallbackReason && (requestedOct || probe.StorageMode == ReflectionProbeStorageMode::Octahedral)) {
                    *outFallbackReason = "octahedral_unavailable_on_backend";
                }
                return ReflectionProbeStorageMode::Cubemap;
            }

            // Global Cubemap policy forces Cubemap storage across all probes for baseline/A-B parity.
            if (settings.ProbeStorageMode == ReflectionProbeStorageMode::Cubemap) {
                if (outFallbackReason && probe.StorageMode == ReflectionProbeStorageMode::Octahedral) {
                    *outFallbackReason = "global_settings_cubemap_override";
                }
                return ReflectionProbeStorageMode::Cubemap;
            }

            // Per-probe Cubemap override keeps individual probes in Cubemap mode even when global policy is Octahedral.
            if (probe.StorageMode == ReflectionProbeStorageMode::Cubemap) {
                return ReflectionProbeStorageMode::Cubemap;
            }

            if (requestedOct) {
                return ReflectionProbeStorageMode::Octahedral;
            }

            // Auto settings + Auto per-probe follows view route decision (Cubemap before M24-B2.2 promotion).
            ViewRoutePolicyInput routeInput{};
            routeInput.ViewKind = RenderViewKind::Main;
            const auto route = ResolveEffectiveViewRoute(backendPolicy, settings, routeInput);
            if (route.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral) {
                return ReflectionProbeStorageMode::Octahedral;
            }
            return ReflectionProbeStorageMode::Cubemap;
        }

        bool ComputeLRUCacheEvictionPlan(
            const std::vector<CaptureCacheSlotInfo>& entries,
            uint64_t budgetBytes,
            uint64_t incomingBytes,
            std::vector<std::string>* outEvictKeys,
            std::string* outReason) {
            if (outEvictKeys) outEvictKeys->clear();
            if (incomingBytes > budgetBytes) {
                SetReason(outReason, "single dynamic probe capture exceeds cache budget");
                return false;
            }

            uint64_t totalExistingBytes = 0ull;
            std::vector<const CaptureCacheSlotInfo*> evictable;
            evictable.reserve(entries.size());
            for (const auto& entry : entries) {
                totalExistingBytes += entry.ByteSize;
                if (!entry.PinProtected) {
                    evictable.push_back(&entry);
                }
            }

            if (totalExistingBytes + incomingBytes <= budgetBytes) {
                SetReason(outReason, "");
                return true;
            }

            std::sort(evictable.begin(), evictable.end(),
                [](const CaptureCacheSlotInfo* a, const CaptureCacheSlotInfo* b) {
                    if (a->LastUsedSequence != b->LastUsedSequence) {
                        return a->LastUsedSequence < b->LastUsedSequence;
                    }
                    return a->ProbeKey < b->ProbeKey;
                });

            uint64_t currentBytes = totalExistingBytes;
            for (const CaptureCacheSlotInfo* candidate : evictable) {
                if (currentBytes + incomingBytes <= budgetBytes) {
                    break;
                }
                currentBytes = (candidate->ByteSize <= currentBytes) ? (currentBytes - candidate->ByteSize) : 0ull;
                if (outEvictKeys) {
                    outEvictKeys->push_back(candidate->ProbeKey);
                }
            }

            if (currentBytes + incomingBytes > budgetBytes) {
                if (outEvictKeys) outEvictKeys->clear();
                SetReason(outReason, "insufficient evictable cache capacity under active pins");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        std::vector<ScheduledCaptureAllocation> ComputeFrameCaptureSchedule(
            const std::vector<ScheduledCaptureWork>& queue,
            uint32_t maxProbesPerFrame,
            uint32_t maxFacesPerFrame) {
            std::vector<ScheduledCaptureAllocation> plan;
            if (queue.empty() || maxProbesPerFrame == 0u || maxFacesPerFrame == 0u) {
                return plan;
            }

            std::vector<ScheduledCaptureWork> ordered = queue;
            std::stable_sort(ordered.begin(), ordered.end(),
                [](const ScheduledCaptureWork& a, const ScheduledCaptureWork& b) {
                    return a.PriorityScore > b.PriorityScore;
                });

            uint32_t remainingFacesBudget = maxFacesPerFrame;
            for (const auto& item : ordered) {
                if (plan.size() >= maxProbesPerFrame || remainingFacesBudget == 0u) {
                    break;
                }
                if (item.RemainingFaces == 0u) {
                    continue;
                }
                const uint32_t facesToRun = std::min(item.RemainingFaces, remainingFacesBudget);
                plan.push_back(ScheduledCaptureAllocation{item.ProbeKey, facesToRun});
                remainingFacesBudget -= facesToRun;
            }
            return plan;
        }
    } // namespace ReflectionCaptureContract

    namespace SSRRaymarchContract {

        glm::vec3 ComputeSpecularF0(const glm::vec3& baseColor, float metallic) {
            const float m = std::clamp(metallic, 0.0f, 1.0f);
            const glm::vec3 safeBase = glm::max(baseColor, glm::vec3(0.0f));
            return glm::mix(glm::vec3(0.04f), safeBase, m);
        }
    } // namespace SSRRaymarchContract

    namespace AreaLightLTCContract {

        namespace {
#define LTC_UINT3 glm::uvec3
#include "../../Resources/Shaders/LTCTables.inc"
#undef LTC_UINT3
        }

        glm::vec4 EvaluateLTC1GridPoint(uint32_t roughIdx, uint32_t viewIdx) {
            const auto p = kLTCPacked[std::min(viewIdx, kTableDim - 1u) * kTableDim + std::min(roughIdx, kTableDim - 1u)];
            return glm::vec4(glm::unpackHalf2x16(p.x), glm::unpackHalf2x16(p.y));
        }

        glm::vec4 EvaluateLTC2GridPoint(uint32_t roughIdx, uint32_t viewIdx) {
            const auto p = kLTCPacked[std::min(viewIdx, kTableDim - 1u) * kTableDim + std::min(roughIdx, kTableDim - 1u)];
            return glm::vec4(glm::unpackHalf2x16(p.z), 0.0f, 0.0f);
        }

        LTCTables BuildValidatedLTCTables() {
            LTCTables out;
            for (uint32_t iy = 0; iy < kTableDim; ++iy) {
                for (uint32_t ix = 0; ix < kTableDim; ++ix) {
                    const size_t idx = static_cast<size_t>(iy) * kTableDim + ix;
                    out.LTC1[idx] = EvaluateLTC1GridPoint(ix, iy);
                    out.LTC2[idx] = EvaluateLTC2GridPoint(ix, iy);
                }
            }
            return out;
        }

        bool ValidateLTCTables(const LTCTables& tables, std::string* outReason) {
            for (uint32_t iy = 0; iy < kTableDim; ++iy) {
                for (uint32_t ix = 0; ix < kTableDim; ++ix) {
                    const size_t idx = static_cast<size_t>(iy) * kTableDim + ix;
                    const glm::vec4& l1 = tables.LTC1[idx];
                    const glm::vec4& l2 = tables.LTC2[idx];
                    for (int c = 0; c < 4; ++c) {
                        if (!std::isfinite(l1[c]) || !std::isfinite(l2[c])) {
                            if (outReason) *outReason = "non-finite LTC table entry";
                            return false;
                        }
                    }
                    const float det = l1.x * l1.w - l1.y * l1.z;
                    if (!std::isfinite(det) || det <= 0.0f) {
                        if (outReason) *outReason = "singular or inverted LTC1 transform matrix";
                        return false;
                    }
                    if (l2.x <= 0.0f || l2.x > 1.02f || l2.y < 0.0f || l2.y > 1.0001f) {
                        if (outReason) *outReason = "LTC2 directional albedo out of physical [0, 1] bounds";
                        return false;
                    }
                }
            }
            // A GGX fit at roughness=1 is not a diffuse identity transform.
            // Accuracy is checked against independent GGX quadrature in contract tests.
            if (outReason) outReason->clear();
            return true;
        }

    } // namespace AreaLightLTCContract

    // =========================================================================
    // 9. Planar Reflection Surface, Mirrored Camera & Clipping Contracts (M15-U5-46)
    // =========================================================================
    namespace PlanarReflectionContract {
        namespace {
            bool IsFiniteVec3(const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }

            bool IsFiniteMat4(const glm::mat4& m) {
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        if (!std::isfinite(m[c][r])) return false;
                    }
                }
                return true;
            }

            glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
                if (!IsFiniteVec3(v)) return fallback;
                const float lenSq = glm::dot(v, v);
                if (!std::isfinite(lenSq) || lenSq <= 1e-12f) return fallback;
                return v * (1.0f / std::sqrt(lenSq));
            }
        } // namespace

        PlanarReflectionSurface BuildSurfaceFromReflector(const RenderPlanarReflector& reflector) {
            PlanarReflectionSurface surface;
            surface.EntityID = reflector.EntityID;
            surface.StableUUID = reflector.StableUUID;
            surface.WorldTransform = reflector.WorldTransform;
            surface.Position = IsFiniteVec3(reflector.Position) ? reflector.Position : glm::vec3(0.0f);

            const glm::vec3 n = SafeNormalize(reflector.Normal, glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 rawT = IsFiniteVec3(reflector.Tangent) ? reflector.Tangent : glm::vec3(1.0f, 0.0f, 0.0f);
            glm::vec3 orthoT = rawT - n * glm::dot(rawT, n);
            if (glm::dot(orthoT, orthoT) <= 1e-10f) {
                const glm::vec3 fallbackAxis = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                orthoT = glm::cross(fallbackAxis, n);
            }
            surface.Normal = n;
            surface.Tangent = SafeNormalize(orthoT, glm::vec3(1.0f, 0.0f, 0.0f));
            surface.Bitangent = SafeNormalize(glm::cross(surface.Normal, surface.Tangent), glm::vec3(0.0f, 0.0f, 1.0f));
            surface.HalfExtents = glm::vec2(
                std::isfinite(reflector.HalfExtents.x) ? std::max(0.01f, reflector.HalfExtents.x) : 5.0f,
                std::isfinite(reflector.HalfExtents.y) ? std::max(0.01f, reflector.HalfExtents.y) : 5.0f);
            surface.CaptureNearPlane = std::isfinite(reflector.CaptureNearPlane) ? std::max(0.01f, reflector.CaptureNearPlane) : 0.1f;
            surface.CaptureFarPlane = std::isfinite(reflector.CaptureFarPlane) ? std::max(surface.CaptureNearPlane + 0.1f, reflector.CaptureFarPlane) : 1000.0f;
            surface.ClipPlaneOffset = std::isfinite(reflector.ClipPlaneOffset) ? reflector.ClipPlaneOffset : 0.0f;
            surface.EdgeFadeDistance = std::isfinite(reflector.EdgeFadeDistance) ? std::max(0.0f, reflector.EdgeFadeDistance) : DefaultEdgeFadeDistance;
            surface.MaxRoughness = std::isfinite(reflector.MaxRoughness) ? std::clamp(reflector.MaxRoughness, 0.02f, 1.0f) : DefaultMaxRoughness;
            surface.Intensity = std::isfinite(reflector.Intensity) ? std::clamp(reflector.Intensity, 0.0f, 10.0f) : 1.0f;
            surface.ClipToExtents = reflector.ClipToExtents;
            surface.Valid = reflector.Enabled &&
                            IsFiniteMat4(surface.WorldTransform) &&
                            IsFiniteVec3(reflector.Position) &&
                            IsFiniteVec3(reflector.Normal);
            return surface;
        }

        float SignedDistanceToPlane(const PlanarReflectionSurface& surface, const glm::vec3& pointWS) {
            if (!surface.Valid || !IsFiniteVec3(pointWS)) return 0.0f;
            return glm::dot(surface.Normal, pointWS - surface.Position);
        }

        glm::vec3 ReflectPoint(const PlanarReflectionSurface& surface, const glm::vec3& pointWS) {
            if (!surface.Valid || !IsFiniteVec3(pointWS)) return pointWS;
            const float dist = glm::dot(surface.Normal, pointWS - surface.Position);
            return pointWS - (2.0f * dist) * surface.Normal;
        }

        glm::vec3 ReflectDirection(const PlanarReflectionSurface& surface, const glm::vec3& dirWS) {
            if (!surface.Valid || !IsFiniteVec3(dirWS)) return dirWS;
            return dirWS - (2.0f * glm::dot(surface.Normal, dirWS)) * surface.Normal;
        }

        glm::mat4 BuildReflectionMatrix(const PlanarReflectionSurface& surface) {
            if (!surface.Valid) return glm::mat4(1.0f);
            const glm::vec3 n = surface.Normal;
            const float d = -glm::dot(n, surface.Position);
            glm::mat4 refl(1.0f);
            refl[0][0] = 1.0f - 2.0f * n.x * n.x;
            refl[1][0] = -2.0f * n.x * n.y;
            refl[2][0] = -2.0f * n.x * n.z;
            refl[3][0] = -2.0f * d * n.x;

            refl[0][1] = -2.0f * n.y * n.x;
            refl[1][1] = 1.0f - 2.0f * n.y * n.y;
            refl[2][1] = -2.0f * n.y * n.z;
            refl[3][1] = -2.0f * d * n.y;

            refl[0][2] = -2.0f * n.z * n.x;
            refl[1][2] = -2.0f * n.z * n.y;
            refl[2][2] = 1.0f - 2.0f * n.z * n.z;
            refl[3][2] = -2.0f * d * n.z;
            return refl;
        }

        glm::mat4 BuildObliqueClipProjectionZO(
            const glm::mat4& projZO,
            const glm::mat4& mirroredView,
            const glm::vec4& worldPlane,
            glm::vec4* outViewPlane,
            bool* outApplied,
            glm::mat4* outObliqueGL) {
            if (outApplied) *outApplied = false;
            if (outObliqueGL) *outObliqueGL = projZO;

            if (!IsFiniteMat4(projZO) || !IsFiniteMat4(mirroredView)) {
                return projZO;
            }
            const float detView = glm::determinant(glm::mat3(mirroredView));
            const float detProj = glm::determinant(projZO);
            if (!std::isfinite(detView) || std::abs(detView) < 1e-6f ||
                !std::isfinite(detProj) || std::abs(detProj) < 1e-12f) {
                return projZO;
            }

            const glm::mat4 invView = glm::inverse(mirroredView);
            const glm::vec4 rawViewPlane = glm::transpose(invView) * worldPlane;
            const float nLen = glm::length(glm::vec3(rawViewPlane));
            if (!std::isfinite(nLen) || nLen < 1e-6f) {
                return projZO;
            }
            const glm::vec4 viewPlane = rawViewPlane / nLen;
            if (outViewPlane) *outViewPlane = viewPlane;

            // Find the opposite far frustum corner in view space corresponding to z_ndc = 0 (Reversed-Z far plane).
            const float sgnX = ((viewPlane.x * projZO[0][0]) >= 0.0f) ? 1.0f : -1.0f;
            const float sgnY = ((viewPlane.y * projZO[1][1]) >= 0.0f) ? 1.0f : -1.0f;
            glm::vec4 q = glm::inverse(projZO) * glm::vec4(sgnX, sgnY, 0.0f, 1.0f);
            if (!std::isfinite(q.w) || std::abs(q.w) < 1e-6f) {
                return projZO;
            }
            q /= q.w;

            const glm::vec4 row3(projZO[0][3], projZO[1][3], projZO[2][3], projZO[3][3]);
            const float row3DotQ = glm::dot(row3, q);
            const float planeDotQ = glm::dot(viewPlane, q);
            if (!std::isfinite(row3DotQ) || !std::isfinite(planeDotQ) ||
                row3DotQ <= 1e-4f || planeDotQ <= 1e-4f) {
                return projZO;
            }

            // Reversed-Z oblique near plane maps the mirror plane to z_clip = w_clip (z_ndc = 1.0)
            // and the opposite far corner q to z_clip = 0 (z_ndc = 0.0): M2' = row3 - scaledPlane.
            const glm::vec4 scaledPlane = viewPlane * (row3DotQ / planeDotQ);
            const glm::vec4 revRow2 = row3 - scaledPlane;
            glm::mat4 obliqueZO = projZO;
            obliqueZO[0][2] = revRow2.x;
            obliqueZO[1][2] = revRow2.y;
            obliqueZO[2][2] = revRow2.z;
            obliqueZO[3][2] = revRow2.w;
            if (!IsFiniteMat4(obliqueZO)) {
                return projZO;
            }

            if (outObliqueGL) {
                glm::mat4 obliqueGL = obliqueZO;
                const glm::vec4 glRow2 = 2.0f * scaledPlane - row3;
                obliqueGL[0][2] = glRow2.x;
                obliqueGL[1][2] = glRow2.y;
                obliqueGL[2][2] = glRow2.z;
                obliqueGL[3][2] = glRow2.w;
                *outObliqueGL = obliqueGL;
            }
            if (outApplied) *outApplied = true;
            return obliqueZO;
        }

        MirroredCameraResult BuildMirroredCamera(
            const PerspectiveCamera& mainCamera,
            const PlanarReflectionSurface& surface,
            const PlanarReflectionPolicy& policy) {
            MirroredCameraResult result;
            if (!surface.Valid) {
                result.Diagnostic = "PLANAR_SURFACE_INVALID: non-finite or disabled reflector surface";
                return result;
            }
            const float signedDist = SignedDistanceToPlane(surface, mainCamera.GetPosition());
            result.CameraSignedDistance = signedDist;
            if (!std::isfinite(signedDist) || signedDist <= std::max(1e-5f, policy.MinCameraPlaneDistance)) {
                result.Diagnostic = "PLANAR_CAMERA_BEHIND_PLANE: camera must remain on the front side of the reflector plane";
                return result;
            }

            const glm::mat4 reflMatrix = BuildReflectionMatrix(surface);
            const glm::mat4 mirroredView = mainCamera.GetViewMatrix() * reflMatrix;
            const glm::vec3 mirroredPos = ReflectPoint(surface, mainCamera.GetPosition());
            if (!IsFiniteMat4(mirroredView) || !IsFiniteVec3(mirroredPos)) {
                result.Diagnostic = "PLANAR_CAMERA_INVALID: mirrored transform is non-finite";
                return result;
            }

            PlanarReflectionSurface clippedSurface = surface;
            clippedSurface.ClipPlaneOffset = surface.ClipPlaneOffset + policy.ClipPlaneOffset;
            const glm::vec4 worldPlane = clippedSurface.WorldPlane();

            PerspectiveCamera mirroredCam = mainCamera;
            // Capture depth range is authored independently from the main view.
            if (mainCamera.GetProjectionType() == CameraProjectionType::Orthographic)
                mirroredCam.SetOrthographic(mainCamera.GetOrthographicSize(), mainCamera.GetAspectRatio(), surface.CaptureNearPlane, surface.CaptureFarPlane);
            else
                mirroredCam.SetPerspective(mainCamera.GetFOV(), mainCamera.GetAspectRatio(), surface.CaptureNearPlane, surface.CaptureFarPlane);
            mirroredCam.SetViewMatrix(mirroredView, mirroredPos);
            const glm::mat4 baseProjZO = mirroredCam.GetUnclippedProjectionMatrixZO();

            glm::vec4 viewPlane{};
            bool obliqueApplied = false;
            glm::mat4 obliqueGL = mainCamera.GetProjectionMatrix();
            const glm::mat4 obliqueZO = BuildObliqueClipProjectionZO(
                baseProjZO, mirroredView, worldPlane, &viewPlane, &obliqueApplied, &obliqueGL);
            if (!obliqueApplied) {
                result.Diagnostic = "PLANAR_CLIP_INVALID: oblique clipping could not be constructed";
                return result;
            }
            mirroredCam.SetCustomProjection(obliqueGL, obliqueZO);

            result.Valid = true;
            result.ObliqueClippingApplied = obliqueApplied;
            result.ReverseWinding = (glm::determinant(glm::mat3(mirroredView)) < 0.0f);
            result.Camera = mirroredCam;
            result.ReflectionMatrix = reflMatrix;
            result.WorldPlane = worldPlane;
            result.ViewPlane = viewPlane;
            return result;
        }

        glm::uvec2 ComputeScaledTargetExtent(uint32_t baseWidth, uint32_t baseHeight, float resolutionScale) {
            return {
                RHI::RHIViewTargets::ComputePlanarTargetDimension(baseWidth, resolutionScale),
                RHI::RHIViewTargets::ComputePlanarTargetDimension(baseHeight, resolutionScale)
            };
        }

        SceneRenderSettings SanitizeCaptureSettings(
            const SceneRenderSettings& mainSettings,
            const PlanarReflectionPolicy& policy) {
            SceneRenderSettings out = mainSettings;
            out.MSAASamples = 1u;
            out.EnableToneMapping = false;
            out.ToneMappingMode = 3; // Linear HDR output preserved in PlanarColor RGBA16F
            out.UsePhysicalCameraExposure = false;
            out.ColorLUTIntensity = 0.0f;
            out.EnableDepthOfField = false;
            out.EnableMotionBlur = false;
            out.EnableFXAA = false;
            out.EnableBloom = false;
            out.EnableAutoExposure = false;
            out.EnableTAA = false;
            out.EnableSSR = policy.AllowSSR;
            out.EnablePlanarReflections = policy.AllowPlanarReflections;
            out.EnableGTAO = false;
            out.EnableContactShadows = false;
            out.EnableVolumetricFog = false;
            out.EnableDDGI = false;
            out.HiZVisualizationLevel = -1;
            out.Wireframe = policy.IncludeEditorOverlays ? mainSettings.Wireframe : false;
            out.ShowPhysicsDebug = policy.IncludeEditorOverlays ? mainSettings.ShowPhysicsDebug : false;
            out.EnableSkybox = policy.IncludeSkybox && mainSettings.EnableSkybox;
            out.EnableParticles = policy.IncludeParticles && mainSettings.EnableParticles;
            out.EnableShadows = policy.IncludeShadows && mainSettings.EnableShadows;
            return out;
        }

        RenderWorld FilterCaptureWorld(
            const RenderWorld& sourceWorld,
            const RenderPlanarReflector& reflector,
            const PlanarReflectionPolicy& policy) {
            RenderWorld out;
            out.Camera = sourceWorld.Camera;
            out.DirectionalLight = sourceWorld.DirectionalLight;
            out.AdditionalDirectionalLights = sourceWorld.AdditionalDirectionalLights;
            out.PointLights = sourceWorld.PointLights;
            out.SpotLights = sourceWorld.SpotLights;
            out.RectLights = sourceWorld.RectLights;
            out.Skybox = sourceWorld.Skybox;
            out.Skybox.Enabled = policy.IncludeSkybox && reflector.CaptureSkybox && sourceWorld.Skybox.Enabled;
            out.EntityToStableUUID = sourceWorld.EntityToStableUUID;
            out.SceneRevision = sourceWorld.SceneRevision;
            out.ViewSceneRevision = sourceWorld.ViewSceneRevision;
            out.SceneInstanceID = sourceWorld.SceneInstanceID;
            out.SceneLifetimeEpoch = sourceWorld.SceneLifetimeEpoch;
            out.TotalEntities = sourceWorld.TotalEntities;

            // Recursion disabled: nested planar reflectors are stripped inside a planar capture.
            out.PlanarReflectors.clear();
            if (!policy.AllowDynamicProbes) {
                out.ReflectionProbes.clear();
            } else {
                out.ReflectionProbes = sourceWorld.ReflectionProbes;
            }
            for (const auto& batch : sourceWorld.VFX.Batches) {
                if (!policy.IncludeParticles && !batch.IncludeInReflectionCaptures) continue;
                RenderVFXEmitterBatch dst = batch;
                dst.ParticleOffset = static_cast<uint32_t>(out.VFX.Particles.size());
                if (batch.ParticleOffset < sourceWorld.VFX.Particles.size()) {
                    const uint32_t avail = static_cast<uint32_t>(sourceWorld.VFX.Particles.size() - batch.ParticleOffset);
                    const uint32_t copyCount = std::min(batch.ParticleCount, avail);
                    out.VFX.Particles.insert(
                        out.VFX.Particles.end(),
                        sourceWorld.VFX.Particles.begin() + batch.ParticleOffset,
                        sourceWorld.VFX.Particles.begin() + batch.ParticleOffset + copyCount);
                    dst.ParticleCount = copyCount;
                } else {
                    dst.ParticleCount = 0;
                }
                if (batch.HeaderIndex < sourceWorld.VFX.EmitterHeaders.size()) {
                    dst.HeaderIndex = static_cast<uint32_t>(out.VFX.EmitterHeaders.size());
                    out.VFX.EmitterHeaders.push_back(sourceWorld.VFX.EmitterHeaders[batch.HeaderIndex]);
                }
                out.VFX.Batches.push_back(std::move(dst));
            }
            if (policy.IncludeEditorOverlays) out.DebugLines = sourceWorld.DebugLines;

            if (!(policy.IncludeShadows && reflector.CaptureShadows)) {
                if (out.DirectionalLight.has_value()) out.DirectionalLight->CastsShadows = false;
                for (auto& dl : out.AdditionalDirectionalLights) dl.CastsShadows = false;
                for (auto& pl : out.PointLights) pl.Shadows.CastShadows = false;
                for (auto& sl : out.SpotLights) sl.Shadows.CastShadows = false;
            }

            std::unordered_set<uint64_t> excludedIds;
            if (reflector.EntityID != 0u) excludedIds.insert(reflector.EntityID);
            if (policy.ExcludeEntityID != 0u) excludedIds.insert(policy.ExcludeEntityID);
            for (uint64_t id : policy.AdditionalExcludedEntityIDs) {
                if (id != 0u) excludedIds.insert(id);
            }

            FilterCaptureSkins(
                sourceWorld.Skins, excludedIds, reflector.StableUUID,
                policy.IncludeOpaqueAndCutout, policy.IncludeTransparent, out.Skins);
            out.Meshes.reserve(sourceWorld.Meshes.size());
            out.MeshTable = sourceWorld.MeshTable;
            out.MaterialTable = sourceWorld.MaterialTable;
            out.SubmeshMaterialIndices = sourceWorld.SubmeshMaterialIndices;
            for (const auto& mesh : sourceWorld.Meshes) {
                // EnTT entity index zero is valid; its stable identity still
                // excludes the receiver without excluding anonymous meshes.
                const bool isReflector = reflector.StableUUID != UUID(0) && mesh.StableUUID == reflector.StableUUID;
                if (isReflector || (mesh.EntityID != 0u && excludedIds.count(static_cast<uint64_t>(mesh.EntityID)) > 0u)) {
                    continue;
                }
                const ResolvedSurface surface = MaterialResolver::Resolve(sourceWorld.GetMaterialRecord(mesh));
                const bool isTransparent =
                    (surface.Surface == SurfaceType::Transparent || surface.Surface == SurfaceType::Additive);
                if (isTransparent && !policy.IncludeTransparent) continue;
                if (!isTransparent && !policy.IncludeOpaqueAndCutout) continue;
                out.Meshes.push_back(mesh);
            }
            FilterCaptureDecals(sourceWorld.Decals, policy.IncludeEditorOverlays, out.Decals);
            return out;
        }

        PlanarReflectionInvalidation EvaluateInvalidation(
            const PlanarReflectionDomainStamps& published,
            const PlanarReflectionDomainStamps& current,
            bool manualRequested) {
            PlanarReflectionInvalidation out;
            out.PlaneChanged = (published.PlaneStamp != current.PlaneStamp);
            out.CameraChanged = (published.CameraStamp != current.CameraStamp);
            out.SceneRevisionChanged = (published.SceneRevision != current.SceneRevision) ||
                                       (published.SceneInstanceID != current.SceneInstanceID) ||
                                       (published.SceneLifetimeEpoch != current.SceneLifetimeEpoch);
            out.GeometryChanged = (published.GeometryStamp != current.GeometryStamp);
            out.MaterialChanged = (published.MaterialStamp != current.MaterialStamp);
            out.LightingChanged = (published.LightingStamp != current.LightingStamp);
            out.AssetChanged = (published.AssetStamp != current.AssetStamp);
            out.SettingsChanged = (published.SettingsStamp != current.SettingsStamp);
            out.TargetExtentChanged = (published.TargetWidth != current.TargetWidth) ||
                                      (published.TargetHeight != current.TargetHeight);
            out.DeviceEpochChanged = (published.DeviceEpoch != current.DeviceEpoch);
            out.ManualRequested = manualRequested;
            return out;
        }
    } // namespace PlanarReflectionContract

    // =========================================================================
    // 10. Volumetric Froxel Fog Resources, Depth Slice & Tier Contracts (M15-U6-A)
    // =========================================================================
    namespace FroxelFogContract {

        namespace {
            static_assert(static_cast<uint8_t>(FroxelFogQuality::High) == RHI::RHIViewTargets::DefaultFroxelQualityTier);
            static_assert(static_cast<uint8_t>(FroxelFogQuality::Ultra) == RHI::RHIViewTargets::MaxFroxelQualityTier);

            uint8_t ResolveQualityTier(FroxelFogQuality quality) {
                const auto tier = static_cast<uint8_t>(quality);
                return tier <= RHI::RHIViewTargets::MaxFroxelQualityTier
                    ? tier : RHI::RHIViewTargets::DefaultFroxelQualityTier;
            }

        }

        uint32_t GetQualityTierCount() {
            return RHI::RHIViewTargets::MaxFroxelQualityTier + 1u;
        }

        const RHI::RHIFroxelTierSpec& GetTierSpec(FroxelFogQuality quality) {
            return *RHI::RHIViewTargets::GetFroxelTierSpec(ResolveQualityTier(quality));
        }

        RHI::RHIFroxelGridExtent ComputeGridExtent(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality) {
            const auto index = static_cast<uint32_t>(quality);
            if (index > RHI::RHIViewTargets::MaxFroxelQualityTier) return {};
            return RHI::RHIViewTargets::ComputeFroxelGridExtent(viewWidth, viewHeight, static_cast<uint8_t>(index));
        }

        bool ResolveDepthRange(float nearDistance, float maxDistance, float& outNear, float& outFar) {
            if (!std::isfinite(nearDistance) || !std::isfinite(maxDistance)) return false;
            if (nearDistance < MinNearDistance || maxDistance <= nearDistance || maxDistance > MaxAllowedDistance) {
                return false;
            }
            // Each half-slice step must exceed one float ULP so both boundaries
            // and centers remain distinct, even at the highest depth resolution.
            static const double minDepthRatio = std::pow(
                1.0 + std::numeric_limits<float>::epsilon(), 2u * GetTierSpec(FroxelFogQuality::Ultra).Limit.Depth);
            if (static_cast<double>(maxDistance) <= static_cast<double>(nearDistance) * minDepthRatio) return false;
            outNear = nearDistance;
            outFar = maxDistance;
            return true;
        }

        FroxelMemoryBudget EstimateMemoryBudget(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality, bool queryDevice) {
            FroxelMemoryBudget budget;
            budget.Extent = ComputeGridExtent(viewWidth, viewHeight, quality);
            if (!budget.Extent.Width || !budget.Extent.Height || !budget.Extent.Depth) {
                budget.AllocatedVolumeCount = 0u;
                return budget;
            }
            budget.FroxelCount = static_cast<uint64_t>(budget.Extent.Width) *
                                 static_cast<uint64_t>(budget.Extent.Height) *
                                 static_cast<uint64_t>(budget.Extent.Depth);
            budget.VolumeBytesPerTexture = budget.FroxelCount * BytesPerFroxelRGBA16F;
            budget.AllocatedVolumeCount = VolumeCount;
            budget.TotalLogicalBytes = budget.VolumeBytesPerTexture * static_cast<uint64_t>(VolumeCount);

            if (queryDevice && RHI::RHIDevice::Get().CanCreateResources()) {
                nri::MemoryDesc memDesc{};
                const auto texDesc = RHI::RHITextureDesc::StorageTexture3D(
                    budget.Extent.Width, budget.Extent.Height, budget.Extent.Depth,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "FroxelBudgetProbe");
                if (RHI::RHITexture::QueryMemoryRequirements(texDesc, memDesc) && memDesc.size > 0u) {
                    budget.DeviceQueryAvailable = true;
                    budget.DeviceBytesPerTexture = memDesc.size;
                    budget.DeviceAllocationAlignment = memDesc.alignment;
                    budget.TotalDeviceReportedBytes = memDesc.size * static_cast<uint64_t>(VolumeCount);
                }
            }
            return budget;
        }

        bool ValidateResourcePolicy(const RHI::RHIViewTargetDesc& desc, const FroxelFogResourcePolicy& policy, std::string* outReason) {
            auto fail = [&](std::string msg) {
                if (outReason) *outReason = std::move(msg);
                return false;
            };
            if (!desc.Width || !desc.Height) return fail("View extent must be non-zero for froxel resources");
            if (!desc.RenderAuxiliary) return fail("Froxel resources require auxiliary view targets");
            if (!desc.EnableDepth || desc.Samples != 1u) return fail("Froxel resources require single-sample depth");
            if (desc.FroxelQuality > RHI::RHIViewTargets::MaxFroxelQualityTier) {
                return fail("Froxel quality tier is out of supported range [0..3]");
            }
            float nearZ = 0.0f, farZ = 0.0f;
            if (!ResolveDepthRange(policy.NearDistance, policy.MaxDistance, nearZ, farZ)) {
                return fail("Froxel depth range [near, max] is invalid or non-finite");
            }
            const auto budget = EstimateMemoryBudget(desc.Width, desc.Height, static_cast<FroxelFogQuality>(desc.FroxelQuality), false);
            if (!budget.FroxelCount || !budget.TotalLogicalBytes) {
                return fail("Computed froxel grid extent is empty");
            }
            if (policy.MaxBudgetBytes > 0u && budget.TotalLogicalBytes > policy.MaxBudgetBytes) {
                return fail("Froxel logical VRAM budget exceeds configured limit");
            }
            if (outReason) outReason->clear();
            return true;
        }

        namespace {
            float SanitizeNonNegative(float value) {
                return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
            }

            glm::vec3 SanitizeNonNegativeVec3(const glm::vec3& value) {
                return { SanitizeNonNegative(value.x), SanitizeNonNegative(value.y), SanitizeNonNegative(value.z) };
            }

            float EffectiveDensity(float density, float intensity) {
                constexpr double maxHalf = 65504.0;
                return static_cast<float>(std::min(maxHalf,
                    static_cast<double>(SanitizeNonNegative(density)) * SanitizeNonNegative(intensity)));
            }

            bool ResolveMediaDepthRange(const SceneRenderSettings& settings, const RenderVolumetricFog* authored,
                                        float& nearZ, float& farZ, bool& usedFallback) {
                usedFallback = false;
                if (authored && authored->Enabled) {
                    if (ResolveDepthRange(settings.FogNearDistance, authored->MaxDistance, nearZ, farZ))
                        return true;
                    usedFallback = true;
                }
                return ResolveDepthRange(settings.FogNearDistance, settings.FogMaxDistance, nearZ, farZ);
            }

            void AppendDiagnostic(std::string& dst, std::string_view msg) {
                if (msg.empty()) return;
                if (!dst.empty()) dst += "; ";
                dst.append(msg);
            }

        }

        void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture, bool hasDepth,
                                      bool& outEnable, uint8_t& outQuality, const RenderVolumetricFog* authored) {
            float nearZ = 0.0f, farZ = 0.0f;
            bool usedFallback = false;
            outEnable = settings.EnableVolumetricFog && !isSubCapture && hasDepth && settings.MSAASamples == 1u &&
                ResolveMediaDepthRange(settings, authored, nearZ, farZ, usedFallback);
            outQuality = outEnable ? ResolveQualityTier(settings.FogQuality) : RHI::RHIViewTargets::DefaultFroxelQualityTier;
        }

        bool RequiresLinearColor(const SceneRenderSettings& settings, const RenderVolumetricFog* authored) {
            return authored && authored->Enabled
                ? EffectiveDensity(authored->Density, authored->Intensity) > 0.0f
                : EffectiveDensity(settings.FogDensity, 1.0f) > 0.0f;
        }

        FroxelMediaState ResolveMediaState(const RenderWorld& world,
                                           const SceneRenderSettings& settings,
                                           const LightingFrame& lightingFrame) {
            FroxelMediaState state;
            const bool useWorld = world.VolumetricFog && world.VolumetricFog->Enabled;
            state.FromWorldComponent = useWorld;

            const float rawDensity = useWorld ? world.VolumetricFog->Density : settings.FogDensity;
            const float rawFalloff = useWorld ? world.VolumetricFog->HeightFalloff : settings.FogHeightFalloff;
            const float rawAsymmetry = useWorld ? world.VolumetricFog->ScatteringAsymmetry : settings.FogScattering;
            const glm::vec3 rawColor = useWorld ? world.VolumetricFog->Color : settings.FogColor;
            const float rawIntensity = useWorld ? world.VolumetricFog->Intensity : 1.0f;
            state.Density = SanitizeNonNegative(rawDensity);
            state.HeightFalloff = SanitizeNonNegative(rawFalloff);
            state.ScatteringAsymmetry = std::isfinite(rawAsymmetry)
                ? std::clamp(rawAsymmetry, -MaxAsymmetry, MaxAsymmetry) : 0.0f;
            state.Albedo = glm::min(SanitizeNonNegativeVec3(rawColor), glm::vec3(1.0f));
            state.Intensity = SanitizeNonNegative(rawIntensity);
            state.EffectiveBaseDensity = EffectiveDensity(state.Density, state.Intensity);

            bool usedFallback = false;
            if (!ResolveMediaDepthRange(settings, useWorld ? &*world.VolumetricFog : nullptr,
                                        state.NearDistance, state.MaxDistance, usedFallback)) {
                state.Diagnostic = "froxel_fog_disabled:invalid_depth_range";
                return state;
            }
            if (usedFallback) {
                state.AuthoredMaxDistanceInvalidFallback = true;
                AppendDiagnostic(state.Diagnostic, "froxel_fog_depth_fallback: invalid authored VolumetricFog MaxDistance");
            }
            state.Valid = true;

            const bool authoredSun = (lightingFrame.DirectionalCount > 0u) && world.DirectionalLight.has_value();
            if (authoredSun && std::isfinite(lightingFrame.Sun.Illuminance) && lightingFrame.Sun.Illuminance > 0.0f) {
                const float lenSq = glm::dot(lightingFrame.Sun.Direction, lightingFrame.Sun.Direction);
                if (std::isfinite(lenSq) && lenSq > 1e-12f) {
                    state.HasDirectionalSun = true;
                    state.SunDirectionToLight = lightingFrame.Sun.Direction * (1.0f / std::sqrt(lenSq));
                    state.SunRadiance = SanitizeNonNegativeVec3(lightingFrame.Sun.Color) *
                        (lightingFrame.Sun.Illuminance * DirectLuxToRadiance);
                }
            }

            const auto hasPositiveColor = [](const glm::vec3& c) {
                const glm::vec3 s = SanitizeNonNegativeVec3(c);
                return s.r > 0.0f || s.g > 0.0f || s.b > 0.0f;
            };
            for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.PointCount, MaxLightingPointLights); ++i) {
                const auto& p = lightingFrame.PointLights[i];
                const bool geomOk = p.Directional ? (glm::dot(p.Position, p.Position) > 1e-12f) : (std::isfinite(p.Radius) && p.Radius > 0.0f);
                if (geomOk && std::isfinite(p.Intensity) && p.Intensity > 0.0f && hasPositiveColor(p.Color)) {
                    state.HasLocalLight = true;
                    break;
                }
            }
            if (!state.HasLocalLight) {
                for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.SpotCount, MaxLightingSpotLights); ++i) {
                    const auto& s = lightingFrame.SpotLights[i];
                    if (std::isfinite(s.Range) && s.Range > 0.0f && std::isfinite(s.Intensity) && s.Intensity > 0.0f && hasPositiveColor(s.Color)) {
                        state.HasLocalLight = true;
                        break;
                    }
                }
            }
            if (!state.HasLocalLight) {
                for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.RectCount, MaxLightingRectLights); ++i) {
                    const auto& r = lightingFrame.RectLights[i];
                    if (std::isfinite(r.Range) && r.Range > 1e-3f && std::isfinite(r.SignedIntensity) && std::abs(r.SignedIntensity) > 0.0f && hasPositiveColor(r.Color)) {
                        state.HasLocalLight = true;
                        break;
                    }
                }
            }

            if (std::isfinite(lightingFrame.Sun.AmbientIntensity) && lightingFrame.Sun.AmbientIntensity > 0.0f) {
                const glm::vec3 amb = SanitizeNonNegativeVec3(lightingFrame.Sun.AmbientColor) * lightingFrame.Sun.AmbientIntensity;
                if (amb.r > 0.0f || amb.g > 0.0f || amb.b > 0.0f) {
                    state.HasAmbientLight = true;
                    state.AmbientRadiance = amb;
                }
            }

            if (!state.HasDirectionalSun) {
                AppendDiagnostic(state.Diagnostic,
                    state.HasLocalLight || state.HasAmbientLight
                        ? "froxel_fog_no_directional_sun: scattering uses authored local or environment radiance"
                        : "froxel_fog_no_directional_sun: unlit scattering uses zero radiance");
            }
            if (!state.HasAnyLighting()) {
                AppendDiagnostic(state.Diagnostic,
                    "froxel_fog_unlit_extinction_only: zero in-scattering with Beer-Lambert extinction preserved");
            }
            return state;
        }

    } // namespace FroxelFogContract

    namespace DDGIContract {
        namespace {
            bool IsFiniteVec3(const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }
        }

        RHI::RHIDDGIAtlasExtent ComputeAtlasExtent(const glm::ivec3& dims, uint32_t cascadeCount) {
            if (dims.x <= 0 || dims.y <= 0 || dims.z <= 0) return {};
            return RHI::RHIViewTargets::ComputeDDGIAtlasExtent(
                static_cast<uint32_t>(dims.x),
                static_cast<uint32_t>(dims.y),
                static_cast<uint32_t>(dims.z),
                cascadeCount);
        }

        int32_t PositiveMod(int32_t value, int32_t modulus) {
            if (modulus <= 0) return 0;
            const int32_t rem = value % modulus;
            return rem < 0 ? (rem + modulus) : rem;
        }

        glm::ivec3 PositiveMod3(const glm::ivec3& value, const glm::ivec3& dims) {
            return {
                PositiveMod(value.x, dims.x),
                PositiveMod(value.y, dims.y),
                PositiveMod(value.z, dims.z)
            };
        }

        uint32_t ResolveEffectiveCascadeCount(const RenderDDGIProbeGrid& grid, std::string* outClampReason) {
            if (outClampReason) outClampReason->clear();
            const uint32_t requested = static_cast<uint32_t>(std::clamp(grid.CascadeCount, 1, static_cast<int>(MaxCascades)));
            if (grid.GridDimensions.x <= 0 || grid.GridDimensions.y <= 0 || grid.GridDimensions.z <= 0) {
                return 1u;
            }
            const uint32_t maxProbes = std::clamp(static_cast<uint32_t>(grid.MaxProbesPerFrame), 1u, HardMaxProbesPerFrame);
            for (uint32_t c = requested; c >= 1u; --c) {
                const auto extent = ComputeAtlasExtent(grid.GridDimensions, c);
                if (!extent.Valid) continue;
                const auto budget = EstimateMemoryBudget(grid.GridDimensions, maxProbes, false, c);
                if (budget.TotalLogicalBytes <= MaxAtlasBudgetBytes) {
                    if (c < requested && outClampReason) {
                        *outClampReason = "DDGI cascades clamped from " + std::to_string(requested) +
                            " to " + std::to_string(c) + " within 64 MiB atlas budget";
                    }
                    return c;
                }
            }
            if (requested > 1u && outClampReason) {
                *outClampReason = "DDGI cascades clamped from " + std::to_string(requested) +
                    " to 1 within 64 MiB atlas budget";
            }
            return 1u;
        }

        glm::vec3 ComputeCascadeSpacing(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx) {
            const float scale = std::isfinite(grid.CascadeSpacingScale)
                ? std::clamp(grid.CascadeSpacingScale, 1.5f, 8.0f)
                : 3.0f;
            const uint32_t clampedIdx = std::min(cascadeIdx, MaxCascades - 1u);
            const float factor = std::pow(scale, static_cast<float>(clampedIdx));
            return glm::max(grid.GridSpacing, glm::vec3(0.05f)) * factor;
        }

        glm::ivec3 ComputeCascadeOriginCell(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos) {
            if (!grid.FollowCamera) {
                return glm::ivec3(0);
            }
            const glm::vec3 spacing = ComputeCascadeSpacing(grid, cascadeIdx);
            const glm::vec3 halfSpanCells = glm::vec3(glm::max(grid.GridDimensions - 1, glm::ivec3(0))) * 0.5f;
            const glm::vec3 idealCellOrigin = (cameraPos - grid.GridOrigin) / spacing - halfSpanCells;
            return glm::ivec3(glm::round(idealCellOrigin));
        }

        glm::vec3 ComputeCascadeWorldOrigin(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos) {
            const glm::vec3 spacing = ComputeCascadeSpacing(grid, cascadeIdx);
            const glm::ivec3 originCell = ComputeCascadeOriginCell(grid, cascadeIdx, cameraPos);
            return grid.GridOrigin + glm::vec3(originCell) * spacing;
        }

        glm::ivec3 ComputeToroidalStorageCoord(const glm::ivec3& localCoord, const glm::ivec3& scrollOffset, const glm::ivec3& dims) {
            return PositiveMod3(localCoord + scrollOffset, dims);
        }

        uint32_t PackUpdateBatchSlot(uint32_t globalProbeIdx, uint32_t cascadeIdx, bool resetSlot) {
            return (globalProbeIdx & 0xFFFFu) |
                   ((cascadeIdx & 0x3u) << 16u) |
                   (resetSlot ? (1u << 18u) : 0u);
        }

        DDGIScrollStep EvaluateCascadeScrollStep(
            const RenderDDGIProbeGrid& grid,
            uint32_t cascadeCount,
            const glm::vec3& cameraPos,
            const DDGIHistoryFrame& previous) {
            DDGIScrollStep step{};
            const uint32_t activeCascades = std::clamp(cascadeCount, 1u, MaxCascades);
            const glm::ivec3 dims = glm::max(grid.GridDimensions, glm::ivec3(1));
            for (uint32_t c = 0u; c < activeCascades; ++c) {
                const glm::ivec3 newOriginCell = ComputeCascadeOriginCell(grid, c, cameraPos);
                step.OriginCell[c] = newOriginCell;
                const bool hasPrev = previous.Valid && previous.CascadeCount == activeCascades &&
                    c < previous.Cascades.size() && previous.Cascades[c].Initialized;
                if (!hasPrev) {
                    step.ScrollOffset[c] = PositiveMod3(newOriginCell, dims);
                    step.DeltaCell[c] = glm::ivec3(0);
                    step.FullReset[c] = true;
                    step.AnyInvalidation = true;
                    continue;
                }
                const glm::ivec3 delta = newOriginCell - previous.Cascades[c].OriginCell;
                step.DeltaCell[c] = delta;
                step.ScrollOffset[c] = PositiveMod3(previous.Cascades[c].ScrollOffset + delta, dims);
                if (std::abs(delta.x) >= dims.x || std::abs(delta.y) >= dims.y || std::abs(delta.z) >= dims.z) {
                    step.FullReset[c] = true;
                    step.AnyInvalidation = true;
                } else if (delta.x != 0 || delta.y != 0 || delta.z != 0) {
                    step.AnyInvalidation = true;
                }
            }
            return step;
        }

        bool ValidateGrid(const RenderDDGIProbeGrid& grid, std::string* outReason) {
            auto fail = [&](const char* msg) {
                if (outReason) *outReason = msg;
                return false;
            };
            if (!std::isfinite(grid.EnergyMultiplier) || grid.EnergyMultiplier < 0.0f)
                return fail("DDGI energy multiplier must be finite and non-negative");
            if (!IsFiniteVec3(grid.GridOrigin) || !IsFiniteVec3(grid.GridSpacing) ||
                grid.GridSpacing.x <= 0.0f || grid.GridSpacing.y <= 0.0f || grid.GridSpacing.z <= 0.0f)
                return fail("DDGI grid origin/spacing must be finite with strictly positive spacing");
            if (grid.GridDimensions.x <= 0 || grid.GridDimensions.y <= 0 || grid.GridDimensions.z <= 0)
                return fail("DDGI grid dimensions must be strictly positive");
            if (grid.CascadeCount < 1 || grid.CascadeCount > static_cast<int>(MaxCascades))
                return fail("DDGI cascade count must be in [1, 3]");
            if (!std::isfinite(grid.CascadeSpacingScale) || grid.CascadeSpacingScale < 1.0f || grid.CascadeSpacingScale > 8.0f)
                return fail("DDGI cascade spacing scale must be in [1.0, 8.0]");
            if (!std::isfinite(grid.CascadeBlendFraction) || grid.CascadeBlendFraction <= 0.0f || grid.CascadeBlendFraction > 0.49f)
                return fail("DDGI cascade blend fraction must be in (0, 0.49]");
            if (!std::isfinite(grid.RelocationMinFrontfaceDist) || grid.RelocationMinFrontfaceDist < 0.0f)
                return fail("DDGI relocation min frontface distance must be finite and non-negative");
            if (!std::isfinite(grid.RelocationMaxOffsetFraction) || grid.RelocationMaxOffsetFraction < 0.0f || grid.RelocationMaxOffsetFraction > 0.49f)
                return fail("DDGI relocation max offset fraction must be in [0, 0.49]");
            const auto singleExtent = ComputeAtlasExtent(grid.GridDimensions, 1u);
            if (!singleExtent.Valid)
                return fail("DDGI grid exceeds bounded probe/atlas budget (max 16384 probes, max 8192 atlas extent)");
            if (!std::isfinite(grid.Hysteresis) || grid.Hysteresis < 0.0f || grid.Hysteresis > 0.99f)
                return fail("DDGI hysteresis must be in [0, 0.99]");
            if (!std::isfinite(grid.ViewBias) || grid.ViewBias < 0.0f ||
                !std::isfinite(grid.NormalBias) || grid.NormalBias < 0.0f)
                return fail("DDGI view and normal bias must be finite and non-negative");
            if (!std::isfinite(grid.UpdateFraction) || grid.UpdateFraction <= 0.0f || grid.UpdateFraction > 1.0f)
                return fail("DDGI update fraction must be in (0, 1]");
            if (grid.MaxProbesPerFrame <= 0)
                return fail("DDGI max probes per frame must be positive");
            if (outReason) outReason->clear();
            return true;
        }

        glm::ivec3 ProbeIndexToCoord(uint32_t probeIndex, const glm::ivec3& dims) {
            if (dims.x <= 0 || dims.y <= 0 || dims.z <= 0) return {0, 0, 0};
            const uint32_t dx = static_cast<uint32_t>(dims.x);
            const uint32_t dz = static_cast<uint32_t>(dims.z);
            const uint32_t plane = dx * dz;
            const uint32_t iy = probeIndex / plane;
            const uint32_t rem = probeIndex % plane;
            const uint32_t iz = rem / dx;
            const uint32_t ix = rem % dx;
            return { static_cast<int>(ix), static_cast<int>(iy), static_cast<int>(iz) };
        }

        uint32_t ProbeCoordToIndex(const glm::ivec3& coord, const glm::ivec3& dims) {
            const glm::ivec3 c = glm::clamp(coord, glm::ivec3(0), glm::max(dims - 1, glm::ivec3(0)));
            return static_cast<uint32_t>((c.y * dims.z + c.z) * dims.x + c.x);
        }

        glm::vec3 ProbeCoordToWorldPos(const glm::ivec3& coord, const RenderDDGIProbeGrid& grid) {
            return grid.GridOrigin + glm::vec3(coord) * grid.GridSpacing;
        }

        glm::vec3 ProbeIndexToWorldPos(uint32_t probeIndex, const RenderDDGIProbeGrid& grid) {
            return ProbeCoordToWorldPos(ProbeIndexToCoord(probeIndex, grid.GridDimensions), grid);
        }

        glm::ivec2 ProbeIndexToAtlasTile(uint32_t probeIndex, uint32_t atlasCols) {
            const uint32_t cols = std::max(1u, atlasCols);
            return { static_cast<int>(probeIndex % cols), static_cast<int>(probeIndex / cols) };
        }

        void ComputeCaptureScratchLayout(uint32_t maxProbesPerFrame, uint32_t& outCols, uint32_t& outRows,
                                         uint32_t& outWidth, uint32_t& outHeight) {
            const uint32_t probes = std::clamp(maxProbesPerFrame, 1u, HardMaxProbesPerFrame);
            const uint32_t totalFaces = probes * FacesPerProbe;
            // Arrange probes cleanly in 4 probe-rows of 6 faces when >= 4 probes, else 1 row per probe
            outCols = probes >= 4u ? 24u : FacesPerProbe * probes;
            outRows = (totalFaces + outCols - 1u) / outCols;
            outWidth = outCols * CaptureFaceResolution;
            outHeight = outRows * CaptureFaceResolution;
        }

        glm::ivec2 CaptureSlotToTile(uint32_t probeSlot, uint32_t faceIndex, uint32_t captureCols) {
            const uint32_t cols = std::max(1u, captureCols);
            const uint32_t linearFace = probeSlot * FacesPerProbe + (faceIndex % FacesPerProbe);
            return { static_cast<int>(linearFace % cols), static_cast<int>(linearFace / cols) };
        }

        uint32_t ComputeStaggeredUpdateCount(uint32_t probeCount, float updateFraction,
                                             uint32_t maxProbesPerFrame, bool resetSeed) {
            if (probeCount == 0u) return 0u;
            const uint32_t hardCap = std::clamp(maxProbesPerFrame, 1u, HardMaxProbesPerFrame);
            const float fraction = std::isfinite(updateFraction) ? std::clamp(updateFraction, 0.01f, 1.0f) : DefaultUpdateFraction;
            if (resetSeed && probeCount <= hardCap) return probeCount;
            const uint32_t desired = std::max(1u, static_cast<uint32_t>(std::ceil(static_cast<double>(probeCount) * fraction)));
            return std::min({ probeCount, hardCap, desired });
        }

        float ComputeProbeMaxDistance(const glm::vec3& gridSpacing) {
            const glm::vec3 safeSpacing = glm::max(gridSpacing, glm::vec3(0.05f));
            return std::clamp(glm::length(safeSpacing) * 1.75f, 4.0f, 120.0f);
        }

        uint64_t ComputeStateHash(const RenderWorld& world, const SceneRenderSettings& settings) {
            uint64_t hash = 1469598103934665603ull;
            const auto mixBytes = [&](const void* data, size_t size) {
                const auto* ptr = static_cast<const uint8_t*>(data);
                for (size_t i = 0; i < size; ++i) {
                    hash ^= ptr[i];
                    hash *= 1099511628211ull;
                }
            };
            const auto mixVal = [&](const auto& v) { mixBytes(&v, sizeof(v)); };
            mixVal(settings.EnableShadows);
            mixVal(settings.EnableSkybox);
            if (world.DDGIProbeGrid) {
                const auto& g = *world.DDGIProbeGrid;
                mixVal(g.Enabled);
                mixVal(g.GridDimensions);
                mixVal(g.GridSpacing);
                mixVal(g.GridOrigin);
                mixVal(g.CascadeCount);
                mixVal(g.CascadeSpacingScale);
                mixVal(g.FollowCamera);
                mixVal(g.EnableProbeRelocation);
                mixVal(g.EnableProbeClassification);
                mixVal(g.BackendMode);
            }
            // Recapture moving geometry and changing radiance through the normal staggered
            // updates. Reset on changes to the light set, grid or material identity.
            mixVal(world.DirectionalLight.has_value());
            mixVal(world.PointLights.size());
            mixVal(world.SpotLights.size());
            mixVal(world.RectLights.size());
            mixVal(world.Skybox.Authored);
            mixVal(world.Skybox.Enabled);
            mixVal(world.Skybox.EnvironmentLighting);
            mixVal(world.Skybox.Type);
            mixBytes(world.Skybox.HDRPath.data(), world.Skybox.HDRPath.size());
            const size_t meshCount = world.Meshes.size();
            mixVal(meshCount);
            for (const auto& m : world.Meshes) {
                const auto& matRec = world.GetMaterialRecord(m);
                const auto* meshRec = world.FindMeshRecord(m);
                mixVal(m.EntityID);
                mixVal(m.StableUUID);
                mixVal(m.CastsShadows);
                mixVal(matRec.AlbedoColor);
                mixVal(matRec.SecondaryColor);
                mixVal(matRec.Emission);
                mixVal(matRec.ContentRevision);
                mixVal(matRec.Roughness);
                mixVal(matRec.Metallic);
                mixVal(matRec.PatternMode);
                mixVal(matRec.TileScale);
                mixVal(matRec.UseCustomShader);
                mixBytes(matRec.CustomShaderPath.data(), matRec.CustomShaderPath.size());
                mixVal(matRec.UseMaterialGraph);
                mixBytes(matRec.MaterialInstancePath.data(), matRec.MaterialInstancePath.size());
                mixBytes(matRec.GraphPermutationKey.data(), matRec.GraphPermutationKey.size());
                mixVal(matRec.MaterialInstanceError);
                mixVal(matRec.GraphOverrides.size());
                for (const auto& ov : matRec.GraphOverrides) {
                    mixBytes(ov.Name.data(), ov.Name.size());
                    mixVal(ov.Type);
                    mixVal(ov.Value);
                }
                mixVal(matRec.GraphTextureOverrides.size());
                for (const auto& tov : matRec.GraphTextureOverrides) {
                    mixBytes(tov.ParameterName.data(), tov.ParameterName.size());
                    mixBytes(tov.TexturePath.data(), tov.TexturePath.size());
                    mixVal(tov.ContentRevision);
                }
                mixBytes(matRec.AlbedoMapPath.data(), matRec.AlbedoMapPath.size());
                mixBytes(matRec.EmissiveMapPath.data(), matRec.EmissiveMapPath.size());
                mixBytes(matRec.MaterialPath.data(), matRec.MaterialPath.size());
                if (matRec.RHIMaterialAsset)
                    mixVal(MaterialResolver::ComputeGeneration(*matRec.RHIMaterialAsset));
                // Each extracted RenderWorld can wrap the same geometry in a fresh view.
                if (meshRec) {
                    if (meshRec->NativeView) {
                        const auto vertices = meshRec->NativeView->GetVertexHandle();
                        const auto indices = meshRec->NativeView->GetIndexHandle();
                        mixVal(vertices.Epoch); mixVal(vertices.Slot); mixVal(vertices.Generation);
                        mixVal(indices.Epoch); mixVal(indices.Slot); mixVal(indices.Generation);
                    }
                    mixVal(meshRec->MeshSourceUUID);
                }
            }
            return hash;
        }

        DDGIMemoryBudget EstimateMemoryBudget(const glm::ivec3& dims, uint32_t maxProbesPerFrame, bool queryDevice, uint32_t cascadeCount) {
            DDGIMemoryBudget budget;
            budget.Extent = ComputeAtlasExtent(dims, cascadeCount);
            if (!budget.Extent.Valid) return budget;
            constexpr uint64_t bytesPerRGBA16F = 8ull;
            budget.IrradianceBytes = static_cast<uint64_t>(budget.Extent.IrradianceWidth) *
                budget.Extent.IrradianceHeight * bytesPerRGBA16F;
            budget.DistanceBytes = static_cast<uint64_t>(budget.Extent.DistanceWidth) *
                budget.Extent.DistanceHeight * bytesPerRGBA16F;
            uint32_t capCols = 0, capRows = 0;
            ComputeCaptureScratchLayout(maxProbesPerFrame, capCols, capRows, budget.CaptureWidth, budget.CaptureHeight);
            // Color (RGBA16F = 8 B/px) + Depth (D32F = 4 B/px) shared across views
            budget.CaptureScratchBytes = static_cast<uint64_t>(budget.CaptureWidth) * budget.CaptureHeight * 12ull;
            budget.TotalLogicalBytes = budget.IrradianceBytes + budget.DistanceBytes + budget.CaptureScratchBytes;
            if (queryDevice && RHI::RHIDevice::Get().CanCreateResources()) {
                nri::MemoryDesc irradMem{}, distMem{};
                const auto irradDesc = RHI::RHITextureDesc::StorageTexture2D(
                    budget.Extent.IrradianceWidth, budget.Extent.IrradianceHeight,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "DDGIIrradBudgetProbe");
                const auto distDesc = RHI::RHITextureDesc::StorageTexture2D(
                    budget.Extent.DistanceWidth, budget.Extent.DistanceHeight,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "DDGIDistBudgetProbe");
                if (RHI::RHITexture::QueryMemoryRequirements(irradDesc, irradMem) && irradMem.size > 0u &&
                    RHI::RHITexture::QueryMemoryRequirements(distDesc, distMem) && distMem.size > 0u) {
                    budget.DeviceQueryAvailable = true;
                    budget.DeviceIrradianceBytes = irradMem.size;
                    budget.DeviceDistanceBytes = distMem.size;
                    budget.TotalDeviceReportedBytes = irradMem.size + distMem.size;
                }
            }
            return budget;
        }

        void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture,
                                      const RenderDDGIProbeGrid* authored,
                                      bool& outEnable, std::array<uint32_t, 3>& outGridDims,
                                      uint32_t* outCascadeCount) {
            outGridDims = {0u, 0u, 0u};
            if (outCascadeCount) *outCascadeCount = 1u;
            outEnable = settings.EnableDDGI && settings.DDGIMaxCascades > 0u &&
                !isSubCapture && settings.MSAASamples == 1u &&
                authored && authored->Enabled && ValidateGrid(*authored);
            if (!outEnable) return;
            outGridDims = {
                static_cast<uint32_t>(authored->GridDimensions.x),
                static_cast<uint32_t>(authored->GridDimensions.y),
                static_cast<uint32_t>(authored->GridDimensions.z)
            };
            if (outCascadeCount) {
                const uint32_t maxTierCascades = std::clamp(settings.DDGIMaxCascades, 1u, MaxCascades);
                *outCascadeCount = std::min(ResolveEffectiveCascadeCount(*authored), maxTierCascades);
            }
        }
    } // namespace DDGIContract

    namespace BloomContract {
        MipExtent ComputeMipExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level) {
            return {
                std::max(1u, fullWidth >> (level + 1u)),
                std::max(1u, fullHeight >> (level + 1u))
            };
        }

    } // namespace BloomContract

    namespace TAAContract {
        glm::mat4 ApplyProjectionJitter(glm::mat4 projection, const glm::vec2& jitter) {
            // Translate in NDC by offset times clip.w, for both perspective and orthographic cameras.
            for (auto column = 0; column < 4; ++column) {
                projection[column].x -= 2.0f * jitter.x * projection[column].w;
                projection[column].y -= 2.0f * jitter.y * projection[column].w;
            }
            return projection;
        }

        TemporalOverlayPolicy ResolveTemporalOverlayPolicy(const SceneRenderSettings& settings) {
            TemporalOverlayPolicy policy{};
            const bool taaActive = settings.EnableTAA && settings.MSAASamples == 1;
            policy.ApplySceneJitter = taaActive;
            policy.ExcludeTransparentFromVelocity = true;
            policy.StampReactiveMask = taaActive;
            policy.DeferPhysicsDebugAfterTAA = taaActive;
            policy.ComposeUIAfterPostProcess = true;
            policy.KeepEditorGizmosUnjittered = true;
            return policy;
        }

    } // namespace TAAContract

    namespace ViewTargetContract {

        SceneRenderSettings ResolveEffectiveSettings(
            const SceneRenderSettings& resolvedSettings,
            bool isSubCapture,
            bool hasDepth,
            const RenderVolumetricFog* fog) {
            SceneRenderSettings settings = resolvedSettings;
            if (isSubCapture) {
                settings.EnablePlanarReflections = false;
                settings.EnableSubsurfaceScattering = false;
            }
            const float requestedScale = isSubCapture
                ? 1.0f
                : (std::isfinite(settings.RenderScale)
                    ? std::clamp(settings.RenderScale, RHI::RHIViewTargets::MinRenderScale, RHI::RHIViewTargets::MaxRenderScale)
                    : 1.0f);
            settings.RenderScale = requestedScale;
            bool enableFroxelTargets = false;
            uint8_t froxelQuality = RHI::RHIViewTargets::DefaultFroxelQualityTier;
            FroxelFogContract::ResolveViewTargetOptions(
                settings, isSubCapture, hasDepth, enableFroxelTargets, froxelQuality, fog);
            const uint8_t activeSampleCount = std::max<uint8_t>(1u, settings.MSAASamples);
            const bool linearFog = enableFroxelTargets && FroxelFogContract::RequiresLinearColor(settings, fog);
            const bool linearReflections =
                (settings.EnableSSR || settings.EnablePlanarReflections) && activeSampleCount == 1u;
            const bool drsScaled = !isSubCapture && (requestedScale < 0.9999f);
            if ((linearReflections || linearFog || drsScaled) && !settings.EnableToneMapping) {
                // Compose scene radiance cleanly before upscaling / tone mapping / gamma conversion.
                settings.EnableToneMapping = true;
                settings.ToneMappingMode = (drsScaled && !linearReflections && !linearFog) ? 3 : 0;
                settings.Exposure = 1.0f;
                settings.Gamma = (drsScaled && !linearReflections && !linearFog) ? 1.0f : 2.2f;
            }
            return settings;
        }

        RHI::RHIViewTargetDesc BuildViewTargetDesc(
            const SceneRenderSettings& resolvedSettings,
            const ViewTargetPolicyInput& input) {
            const uint8_t activeSampleCount = std::max<uint8_t>(1u, resolvedSettings.MSAASamples);
            RHI::RHIViewTargetDesc desc;
            desc.Width = std::max(1u, input.Width);
            desc.Height = std::max(1u, input.Height);
            uint32_t internalW = desc.Width;
            uint32_t internalH = desc.Height;
            RHI::RHIViewTargets::ComputeInternalRenderExtent(
                desc.Width, desc.Height,
                input.IsSubCapture ? 1.0f : resolvedSettings.RenderScale,
                internalW, internalH);
            desc.InternalWidth = (internalW != desc.Width || internalH != desc.Height) ? internalW : 0u;
            desc.InternalHeight = (internalW != desc.Width || internalH != desc.Height) ? internalH : 0u;
            desc.ColorFormat = input.ColorFormat;
            desc.DepthFormat = input.DepthFormat;
            desc.NormalFormat = input.NormalFormat;
            desc.Samples = activeSampleCount;
            desc.EnableDepth = input.EnableDepth;
            desc.OwnPrimary = input.OwnPrimary;
            desc.RenderAuxiliary = input.RenderAuxiliary;
            desc.FXAA = resolvedSettings.EnableFXAA && !(resolvedSettings.EnableTAA && activeSampleCount == 1u);

            const bool wantsSSS = !input.IsSubCapture && input.WantsSubsurface &&
                resolvedSettings.EnableSubsurfaceScattering && activeSampleCount == 1u;
            desc.EnableSubsurface = wantsSSS;
            desc.EnableGTAO = resolvedSettings.EnableGTAO || resolvedSettings.EnableContactShadows;
            desc.EnableHiZ = resolvedSettings.EnableSSR || resolvedSettings.HiZVisualizationLevel >= 0;
            const bool enablePlanarTargets = resolvedSettings.EnablePlanarReflections && !input.IsSubCapture;
            desc.EnableReflectionTerms =
                (resolvedSettings.EnableSSR || enablePlanarTargets) && activeSampleCount == 1u;
            desc.EnablePlanarReflection = enablePlanarTargets;
            desc.PlanarResolutionScale = enablePlanarTargets
                ? std::clamp(resolvedSettings.PlanarReflectionResolutionScale,
                             RHI::RHIViewTargets::MinPlanarResolutionScale,
                             RHI::RHIViewTargets::MaxPlanarResolutionScale)
                : 0.5f;
            desc.EnableBloom = resolvedSettings.EnableBloom;
            desc.EnableAutoExposure = resolvedSettings.EnableAutoExposure;

            std::array<uint32_t, 3> ddgiDims{0u, 0u, 0u};
            uint32_t ddgiCascades = 1u;
            DDGIContract::ResolveViewTargetOptions(
                resolvedSettings, input.IsSubCapture, input.DDGIProbeGrid, desc.EnableDDGI, ddgiDims, &ddgiCascades);
            desc.DDGIGridX = ddgiDims[0];
            desc.DDGIGridY = ddgiDims[1];
            desc.DDGIGridZ = ddgiDims[2];
            desc.DDGICascadeCount = ddgiCascades;

            FroxelFogContract::ResolveViewTargetOptions(
                resolvedSettings, input.IsSubCapture, desc.EnableDepth,
                desc.EnableVolumetricFog, desc.FroxelQuality, input.VolumetricFog);

            desc.EnableNormal = desc.EnableGTAO || resolvedSettings.EnableSSR ||
                enablePlanarTargets || desc.EnableSubsurface;
            desc.EnableScreenStorage = desc.EnableGTAO || resolvedSettings.EnableSSR;
            desc.HDR = resolvedSettings.EnableToneMapping || desc.EnableReflectionTerms ||
                (desc.EnableVolumetricFog && FroxelFogContract::RequiresLinearColor(resolvedSettings, input.VolumetricFog));

            if (resolvedSettings.EnableTAA) {
                desc.HistoryCount = 2;
                desc.EnableVelocity = (activeSampleCount == 1u);
                desc.EnableReactive = (activeSampleCount == 1u);
            } else {
                desc.HistoryCount = 0;
                desc.EnableVelocity = resolvedSettings.EnableMotionBlur && (activeSampleCount == 1u);
                desc.EnableReactive = false;
            }
            const auto& caps = RHI::RHIDevice::Get().GetCapabilities();
            desc.UseTransientIntermediates = desc.RenderAuxiliary &&
                activeSampleCount == 1u &&
                !input.IsSubCapture &&
                caps.HasPlacedResourcePrimitives;

            return desc;
        }

        RHI::RHIViewTargetDesc DeriveExpectedViewTargetDesc(
            const RHI::RHIViewTargetDesc& requiredDesc,
            const RHI::RHIViewTargetDesc& currentTargetDesc) {
            RHI::RHIViewTargetDesc expected = requiredDesc;
            expected.OwnPrimary = currentTargetDesc.OwnPrimary;
            expected.UseTransientIntermediates = currentTargetDesc.UseTransientIntermediates;
            expected.HistoryCount = currentTargetDesc.HistoryCount;
            expected.EnableVelocity = currentTargetDesc.EnableVelocity;
            expected.EnableReactive = currentTargetDesc.EnableReactive;
            expected.EnableSubsurface = currentTargetDesc.EnableSubsurface;
            expected.EnableNormal = requiredDesc.EnableNormal || currentTargetDesc.EnableNormal;
            expected.EnableScreenStorage = requiredDesc.EnableScreenStorage || currentTargetDesc.EnableScreenStorage;
            return expected;
        }

    } // namespace ViewTargetContract

} // namespace Kite
