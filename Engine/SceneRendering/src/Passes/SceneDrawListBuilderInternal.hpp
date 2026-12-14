#pragma once

#include "SceneDrawListBuilder.hpp"
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/ShaderSurface.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <unordered_set>


namespace Kite::Passes::Detail {
    using namespace Kite::RHI;

    inline constexpr uint32_t kForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

        struct MaterialDedupeKey {
            uint64_t Generation = 0;
            uint32_t TextureFlags = 0;
            uint32_t DecalReceiverMask = 0xFFFFFFFFu;
            uint32_t LightChannelMask = 0xFFFFFFFFu;
            bool IsSkinned = false;
            bool RefractionReady = false;
            float SubsurfaceObjectKey = 0.0f;
            glm::vec4 MaterialExtra{0.0f};
            glm::vec4 LODDitherParams{0.0f};
            float ColorPrimaryAlpha = 1.0f;
            float ParamsX = 1.0f;
            std::array<uint64_t, static_cast<size_t>(RHITextureSlot::Count)> TextureHandles{};

            bool operator==(const MaterialDedupeKey& o) const {
                return Generation == o.Generation &&
                       TextureFlags == o.TextureFlags &&
                       DecalReceiverMask == o.DecalReceiverMask &&
                       LightChannelMask == o.LightChannelMask &&
                       IsSkinned == o.IsSkinned &&
                       RefractionReady == o.RefractionReady &&
                       SubsurfaceObjectKey == o.SubsurfaceObjectKey &&
                       std::memcmp(&MaterialExtra, &o.MaterialExtra, sizeof(MaterialExtra)) == 0 &&
                       std::memcmp(&LODDitherParams, &o.LODDitherParams, sizeof(LODDitherParams)) == 0 &&
                       std::memcmp(&ColorPrimaryAlpha, &o.ColorPrimaryAlpha, sizeof(float)) == 0 &&
                       std::memcmp(&ParamsX, &o.ParamsX, sizeof(float)) == 0 &&
                       TextureHandles == o.TextureHandles;
            }
        };
        static_assert(std::is_trivially_copyable_v<MaterialDedupeKey>,
                      "MaterialDedupeKey must be trivially copyable with zero heap strings");

        struct MaterialDedupeKeyHash {
            size_t operator()(const MaterialDedupeKey& k) const {
                uint64_t h = 1469598103934665603ull;
                const auto mix = [&](uint64_t v) {
                    h = (h ^ v) * 1099511628211ull;
                };
                mix(k.Generation);
                mix(k.TextureFlags);
                mix(k.DecalReceiverMask);
                mix(k.LightChannelMask);
                mix(k.IsSkinned ? 1ull : 0ull);
                mix(k.RefractionReady ? 1ull : 0ull);
                mix(std::bit_cast<uint32_t>(k.SubsurfaceObjectKey));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.x));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.y));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.z));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.w));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.x));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.y));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.z));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.w));
                mix(std::bit_cast<uint32_t>(k.ColorPrimaryAlpha));
                mix(std::bit_cast<uint32_t>(k.ParamsX));
                for (const uint64_t handle : k.TextureHandles) mix(handle);
                return static_cast<size_t>(h);
            }
        };

        struct CachedBuiltinSlot {
            uint32_t DrawResourceIndex = 0;
            bool Fallback = false;
            std::string Diagnostic;
            std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)> Textures;
            uint32_t FinalTextureFlags = 0;
            uint64_t FinalizedGeneration = 0;
        };

        /// Resolves built-in PBR texture slots and finalizes surface generation identically for visible and culled items.
        inline bool ResolveBuiltinTextureBindings(ResolvedSurface& surface,
                                           MaterialTextureCache* materialTextures,
                                           const CaptureFeedbackFilter& feedbackFilter,
                                           std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)>& outTextures,
                                           uint32_t& outEffectiveFlags) {
            outEffectiveFlags = surface.TextureFlags;
            for (uint32_t slot = 0; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
                std::shared_ptr<const RHITexture> texture;
                if (outEffectiveFlags & (1u << slot)) {
                    const auto& binding = surface.Textures[slot];
                    texture = binding.Native;
                    if (!texture && materialTextures) {
                        std::string diagnostic;
                        texture = materialTextures->Get(binding.Path, slot == 0 || slot == 5, &diagnostic);
                        if (!diagnostic.empty()) {
                            surface.Fallback = true;
                            surface.Diagnostic = std::move(diagnostic);
                        }
                    }
                }
                if (texture && feedbackFilter.IsFeedbackTexture(*texture)) texture.reset();
                if (!texture) {
                    outEffectiveFlags &= ~(1u << slot);
                    texture = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(slot));
                }
                if (!texture || !texture->GetSRV()) return false;
                outTextures[slot] = std::move(texture);
                surface.Textures[slot].Native = outTextures[slot];
            }
            return FinalizeSurfaceTextureBindings(surface, outTextures, outEffectiveFlags);
        }

        /// Resolves custom-shader texture requests and finalizes surface generation identically for visible and culled items.
        inline bool ResolveCustomTextureRequests(ResolvedSurface& surface,
                                          std::span<TextureRequest> requests,
                                          MaterialTextureCache* materialTextures,
                                          const CaptureFeedbackFilter& feedbackFilter,
                                          ViewContext& viewCtx,
                                          std::span<std::shared_ptr<const RHITexture>> outTextures) {
            if (outTextures.size() < requests.size()) return false;
            for (size_t i = 0; i < requests.size(); ++i) {
                auto& request = requests[i];
                std::shared_ptr<const RHITexture> texture = request.Native;
                std::string overrideDiag;
                if (!texture && materialTextures && !request.ResolvedPath.empty()) {
                    texture = materialTextures->Get(request.ResolvedPath, request.Role == TextureRole::Color, &overrideDiag);
                    if (!overrideDiag.empty()) {
                        surface.Diagnostic = overrideDiag;
                    }
                }
                if (!texture && request.FallbackNative && request.FallbackNative->IsValid()) {
                    texture = request.FallbackNative;
                    viewCtx.Diagnostics().AddFallback("material_instance_texture_missing: fell back to parent master default");
                } else if (!texture && !overrideDiag.empty()) {
                    surface.Fallback = true;
                    viewCtx.Diagnostics().AddFallback(overrideDiag);
                }
                if (texture && feedbackFilter.IsFeedbackTexture(*texture)) {
                    texture = texture->GetDesc().IsCubeMap
                        ? RHIMaterial::GetDefaultPrefilterCubemap()
                        : RHIMaterial::GetDefaultBlackTexture();
                    viewCtx.Diagnostics().AddFallback("capture_feedback_suppressed: dynamic cubemap material input");
                }
                if (!texture) {
                    texture = request.IsTextureArray
                        ? (request.Role == TextureRole::TangentNormal
                            ? RHIMaterial::GetDefaultFlatNormalTexture2DArray()
                            : RHIMaterial::GetDefaultWhiteTexture2DArray())
                        : (request.Role == TextureRole::TangentNormal
                            ? RHIMaterial::GetDefaultFlatNormalTexture()
                            : RHIMaterial::GetDefaultWhiteTexture());
                }
                if (!texture || !texture->GetSRV()) return false;
                request.Native = texture;
                outTextures[i] = std::move(texture);
            }
            return FinalizeSurfaceTextureBindings(surface, outTextures.first(requests.size()), requests, surface.TextureFlags);
        }

        inline uint64_t HashTextureBindingPath(std::string_view path) noexcept {
            uint64_t h = 14695981039346656037ull;
            for (const unsigned char c : path) {
                h ^= c;
                h *= 1099511628211ull;
            }
            return h & 0x7FFFFFFFFFFFFFFFull;
        }

        inline MaterialDedupeKey MakeMaterialDedupeKey(const DrawItem& item, bool refractionReady) {
            MaterialDedupeKey key;
            key.Generation = item.Surface.Generation;
            key.TextureFlags = item.Surface.TextureFlags;
            key.DecalReceiverMask = item.DecalReceiverMask;
            key.LightChannelMask = item.LightChannelMask;
            key.IsSkinned = item.IsSkinned;
            key.RefractionReady = refractionReady;
            key.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
            key.MaterialExtra = item.PushConsts.MaterialExtra;
            key.LODDitherParams = item.LODDitherParams;
            key.ColorPrimaryAlpha = item.PushConsts.ColorPrimary.a;
            key.ParamsX = item.PushConsts.Params.x;
            for (size_t s = 0; s < key.TextureHandles.size(); ++s) {
                const auto& binding = item.Surface.Textures[s];
                if ((item.Surface.TextureFlags & (1u << s)) != 0u) {
                    if (binding.Native) {
                        const auto h = binding.Native->GetHandle();
                        key.TextureHandles[s] = (1ull << 63) | (static_cast<uint64_t>(h.Slot) << 32) | h.Generation;
                    } else {
                        key.TextureHandles[s] = HashTextureBindingPath(binding.Path);
                    }
                }
            }
            return key;
        }

        inline bool CanShareInstanceBatch(const DrawItem& a, const DrawItem& b, uint32_t currentCount) {
            if (currentCount >= MaxInstancedBatchCount) return false;
            if (a.IsSkinned || b.IsSkinned) return false;
            if (a.UseCustomShader || b.UseCustomShader) return false;
            if (a.HandledByVisibilityBuffer != b.HandledByVisibilityBuffer) return false;
            if (a.HandledByGPUIndirect != b.HandledByGPUIndirect) return false;
            if (!a.PreparedPipeline || a.PreparedPipeline != b.PreparedPipeline) return false;
            if (a.DrawResourceIndex != b.DrawResourceIndex) return false;
            if (a.LODIndex != b.LODIndex) return false;
            if (std::abs(a.LODDitherParams.x) > 0.5f || std::abs(b.LODDitherParams.x) > 0.5f) return false;
            if (a.RenderQueue != b.RenderQueue || a.SurfaceType != b.SurfaceType ||
                a.CullMode != b.CullMode || a.DepthWrite != b.DepthWrite ||
                a.DecalReceiverMask != b.DecalReceiverMask || a.LightChannelMask != b.LightChannelMask ||
                a.SubmeshIndex != b.SubmeshIndex) {
                return false;
            }
            if (a.SubsurfaceObjectKey != 0.0f || b.SubsurfaceObjectKey != 0.0f) return false;
            if (!a.Mesh || !b.Mesh ||
                a.Mesh->GetVertexHandle() != b.Mesh->GetVertexHandle() ||
                a.Mesh->GetIndexHandle() != b.Mesh->GetIndexHandle()) {
                return false;
            }
            return std::memcmp(&a.PushConsts.ColorPrimary, &b.PushConsts.ColorPrimary, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.ColorSecondary, &b.PushConsts.ColorSecondary, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.Params, &b.PushConsts.Params, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.MaterialExtra, &b.PushConsts.MaterialExtra, sizeof(glm::vec4)) == 0;
        }

        struct ForwardBindTracker {
            const RHIPipelineLayout* Layout = nullptr;
            nri::Pipeline* Pipeline = nullptr;
            nri::Descriptor* MaterialCBV = nullptr;
            nri::DescriptorSet* MaterialSet = nullptr;
            nri::Descriptor* InstanceCBV = nullptr;
            uint32_t InstanceCBOffset = 0;
            bool SkinningSetBound = false;
            const RHIMeshView* Mesh = nullptr;
            const RHISkinnedMeshView* SkinnedMesh = nullptr;
            bool OcclusionAndFogBound = false;

            void BindForwardLayoutAndGlobals(RHICommandBuffer& commands, const ForwardDrawBindState& state) {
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
                Layout = state.ForwardPipelineLayout;
                Pipeline = nullptr;
                MaterialCBV = nullptr;
                MaterialSet = nullptr;
                InstanceCBV = state.DefaultInstanceCBV;
                InstanceCBOffset = 0;
                SkinningSetBound = false;
                Mesh = nullptr;
                SkinnedMesh = nullptr;
                OcclusionAndFogBound = false;
            }
        };

        inline bool ShouldSkipOpaqueItem(const DrawItem& item, bool stage1PreOpaque) {
            return item.HandledByVisibilityBuffer ||
                   item.HandledByGPUIndirect ||
                   (stage1PreOpaque && (!item.DepthWrite || item.SkipStage1OrDepthPrepass));
        }

} // namespace Kite::Passes::Detail

namespace Kite::Passes {
    struct SceneDrawListBuilder::FrameScratch {
        struct ParamPatchSlot {
            size_t BufferIndex = 0;
            uint32_t Offset = 0;
            UniformKind Kind = UniformKind::Float32;
            MaterialValueType ValueType = MaterialValueType::Float;
        };
        struct ParamPatchTable {
            struct ModelSlot {
                size_t BufferIndex = 0;
                uint32_t Offset = 0;
            };
            std::vector<ModelSlot> ModelSlots;
            std::unordered_map<std::string, std::vector<ParamPatchSlot>> Params;
        };
        struct GraphTemplateKey {
            uint64_t GenerationID = 0ull;
            uint64_t BaseSurfaceGeneration = 0ull;
            uint64_t TextureOverrideKey = 0ull;
            uint32_t SubsurfaceKeyBits = 0u;
            bool IsSkinned = false;
            bool operator==(const GraphTemplateKey&) const = default;
        };
        struct GraphTemplateKeyHash {
            size_t operator()(const GraphTemplateKey& k) const noexcept {
                size_t h = std::hash<uint64_t>{}(k.GenerationID);
                h ^= std::hash<uint64_t>{}(k.BaseSurfaceGeneration) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint64_t>{}(k.TextureOverrideKey) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.SubsurfaceKeyBits) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<bool>{}(k.IsSkinned) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct CachedGraphTemplate {
            ResolvedSurface Surface;
            PackedMaterialResultData PackedConstants;
            std::vector<TextureRequest> TextureRequests;
            glm::mat4 WorldMat{ 1.0f };
            bool Valid = false;
        };
        struct SharedCustomViewSetKey {
            const RHI::RHIPipelineLayout* Layout = nullptr;
            const nri::Descriptor* Space0SceneCBV = nullptr;
            uint32_t SetIndex = 0u;
            uint32_t RegisterSpace = 0u;
            uint64_t GenerationID = 0ull;
            uint8_t Flags = 0u;
            bool operator==(const SharedCustomViewSetKey&) const = default;
        };
        struct SharedCustomViewSetKeyHash {
            size_t operator()(const SharedCustomViewSetKey& k) const noexcept {
                size_t h = std::hash<const void*>{}(k.Layout);
                h ^= std::hash<const void*>{}(k.Space0SceneCBV) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.SetIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.RegisterSpace) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint64_t>{}(k.GenerationID) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint8_t>{}(k.Flags) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct SharedCustomCBVKey {
            ShaderAddress Address{};
            uint64_t BytesHash = 0ull;
            size_t ByteSize = 0u;
            bool operator==(const SharedCustomCBVKey&) const = default;
        };
        struct SharedCustomCBVKeyHash {
            size_t operator()(const SharedCustomCBVKey& k) const noexcept {
                size_t h = std::hash<uint64_t>{}(k.BytesHash);
                h ^= std::hash<uint32_t>{}(k.Address.RegisterSpace) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.Address.RegisterIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<size_t>{}(k.ByteSize) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct SharedCustomCBVEntry {
            std::vector<uint8_t> Bytes;
            nri::Descriptor* CBV = nullptr;
        };
        struct PendingCBVCache {
            SharedCustomCBVKey Key;
            size_t BufferIndex = 0u;
            nri::Descriptor* CBV = nullptr;
        };

        // Reused BuildQueues scratch containers
        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> CustomFingerprints;
        std::unordered_map<std::string, std::string> GraphFingerprints;
        std::unordered_map<std::string, SelectedMaterialGraph> SelectedGraphCache;
        std::string TempGraphCacheKey;
        uint64_t ParamPatchDeviceEpoch = UINT64_MAX;
        const CustomProgramCache* ParamPatchCacheOwner = nullptr;
        std::unordered_map<uint64_t, ParamPatchTable> ParamPatchTables;
        std::unordered_map<GraphTemplateKey, CachedGraphTemplate, GraphTemplateKeyHash> GraphTemplateCache;
        std::vector<std::optional<ResolvedSurface>> ResolvedMaterialCache;

        // Reused PrepareQueueResources scratch containers
        std::unordered_map<Detail::MaterialDedupeKey, Detail::CachedBuiltinSlot, Detail::MaterialDedupeKeyHash> BuiltinCache;
        std::unordered_map<SharedCustomViewSetKey, nri::DescriptorSet*, SharedCustomViewSetKeyHash> SharedViewSets;
        std::unordered_set<const void*> DeclaredMainReads;
        std::unordered_set<const void*> DeclaredStage1Reads;
        std::unordered_map<SharedCustomCBVKey, std::vector<SharedCustomCBVEntry>, SharedCustomCBVKeyHash> SharedCustomCBVs;
        std::vector<PendingCBVCache> PendingCBVs;
        using PackedBufferVec = decltype(PackedMaterialResultData::Buffers);
        PackedBufferVec CustomBuffersScratch;
        std::vector<RHI::RHIDescriptorPool::RHISingleDescriptorRangeUpdate> OverflowUpdatesScratch;
        std::vector<nri::DescriptorSet*> OverflowSetsScratch;
        std::vector<nri::Descriptor*> OverflowBufferCBVsScratch;
        std::vector<CustomDrawResources::BindlessDrawInstanceRecord> BindlessInstanceRecordsScratch;
        std::vector<nri::DrawIndexedDesc> BindlessIndirectArgsScratch;
    };
} // namespace Kite::Passes
