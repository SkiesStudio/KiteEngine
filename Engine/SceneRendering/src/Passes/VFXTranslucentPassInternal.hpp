#pragma once

#include "VFXTranslucentPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "VFXSimulationPass.hpp"
#include "VFXViewPreparePass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/ClusteredLightData.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <array>
#include <cstring>


namespace Kite::Passes::Detail {
    using namespace Kite::RHI;

        inline uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }

        inline uint32_t PackRenderFlags(const RenderVFXEmitterBatch& batch,
                                 nri::Descriptor* texSRV,
                                 nri::Descriptor* normSRV,
                                 nri::Descriptor* flowSRV,
                                 bool softEnabled,
                                 bool softDepthAvailable) {
            uint32_t flags = 0u;
            if (texSRV && batch.UseTexture) flags |= VFXDrawFlag_HasTexture;
            if (batch.SubFrameBlending) flags |= VFXDrawFlag_SubFrameBlending;
            if (normSRV && batch.UseNormalMap) flags |= VFXDrawFlag_HasNormalMap;
            if (batch.LightingEnabled) flags |= VFXDrawFlag_LightingEnabled;
            if (batch.NearFadeEnabled) flags |= VFXDrawFlag_NearFadeEnabled;
            if (batch.FarFadeEnabled) flags |= VFXDrawFlag_FarFadeEnabled;
            if (softEnabled && batch.SoftnessDistance > 0.0f) flags |= VFXDrawFlag_SoftParticles;
            if (softDepthAvailable) flags |= VFXDrawFlag_SoftDepthAvailable;
            if (batch.GeometryMode == VFXGeometryMode::Billboard) flags |= VFXDrawFlag_IsBillboard;
            if (flowSRV && batch.Material.UseFlowMap && batch.Material.FlowMapStrength > 0.0f) flags |= VFXDrawFlag_HasFlowMap;
            flags |= (static_cast<uint32_t>(batch.ShadingModel) & 3u) << 7u;
            flags |= (static_cast<uint32_t>(batch.BlendMode) & 7u) << 9u;
            return flags;
        }

        inline CullMode ParseGraphCull(std::string_view mode) {
            if (mode == "Back") return CullMode::Back;
            if (mode == "Front") return CullMode::Front;
            return CullMode::None;
        }

        inline const char* OffscreenDepthDSName(bool preTransparent, VFXRenderResolution res) {
            if (res == VFXRenderResolution::Quarter) {
                return preTransparent ? "VFXOffscreenPreDepthDS_Quarter" : "VFXOffscreenPostDepthDS_Quarter";
            }
            return preTransparent ? "VFXOffscreenPreDepthDS_Half" : "VFXOffscreenPostDepthDS_Half";
        }

        inline const char* OffscreenAccumName(bool preTransparent, VFXRenderResolution res) {
            if (res == VFXRenderResolution::Quarter) {
                return preTransparent ? "VFXOffscreenPreAccum_Quarter" : "VFXOffscreenPostAccum_Quarter";
            }
            return preTransparent ? "VFXOffscreenPreAccum_Half" : "VFXOffscreenPostAccum_Half";
        }

        inline const char* OffscreenCompositeName(bool preTransparent, VFXRenderResolution res) {
            if (res == VFXRenderResolution::Quarter) {
                return preTransparent ? "VFXOffscreenPreComposite_Quarter" : "VFXOffscreenPostComposite_Quarter";
            }
            return preTransparent ? "VFXOffscreenPreComposite_Half" : "VFXOffscreenPostComposite_Half";
        }

        inline bool HasStageTierDraws(const std::vector<VFXPreparedDrawItem>& draws,
                                      bool preTransparent,
                                      VFXRenderResolution res,
                                      bool allowHalf,
                                      bool allowQuarter) {
            for (const auto& draw : draws) {
                if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != preTransparent) continue;
                const uint32_t count = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
                if (count == 0u) continue;
                VFXRenderResolution eff = VFXRenderResolution::Full;
                if (!draw.UseMaterialGraph) {
                    if (draw.RenderResolution == VFXRenderResolution::Half && allowHalf) {
                        eff = VFXRenderResolution::Half;
                    } else if (draw.RenderResolution == VFXRenderResolution::Quarter && allowQuarter) {
                        eff = VFXRenderResolution::Quarter;
                    }
                }
                if (eff == res) return true;
            }
            return false;
        }

        inline void RecordGeometryDraw(RHICommandBuffer& commands,
                                const VFXPreparedDrawItem& draw,
                                const RHIBuffer& quadIndexBuffer,
                                const RHIBuffer& ribbonIndexBuffer,
                                nri::Buffer*& boundQuadOrRibbonIB,
                                nri::IndexType& boundIndexType) {
            if (draw.IsGpuIndirect) {
                if (!draw.GpuIndirectArgsBuffer || !draw.GpuIndirectArgsBuffer->IsValid()) return;
                if (draw.GeometryMode == VFXGeometryMode::Mesh) {
                    if (!draw.MeshView || !draw.MeshView->IsValid()) return;
                    boundQuadOrRibbonIB = nullptr;
                    draw.MeshView->Bind(commands);
                } else if (draw.GeometryMode == VFXGeometryMode::Ribbon) {
                    if (!draw.GpuRibbonIndicesBuffer || !draw.GpuRibbonIndicesBuffer->IsValid()) return;
                    if (boundQuadOrRibbonIB != draw.GpuRibbonIndicesBuffer->GetNative() ||
                        boundIndexType != nri::IndexType::UINT32) {
                        commands.SetIndexBuffer(*draw.GpuRibbonIndicesBuffer, 0u, nri::IndexType::UINT32);
                        boundQuadOrRibbonIB = draw.GpuRibbonIndicesBuffer->GetNative();
                        boundIndexType = nri::IndexType::UINT32;
                    }
                } else {
                    if (!quadIndexBuffer.IsValid()) return;
                    if (boundQuadOrRibbonIB != quadIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT16) {
                        commands.SetIndexBuffer(quadIndexBuffer, 0u, nri::IndexType::UINT16);
                        boundQuadOrRibbonIB = quadIndexBuffer.GetNative();
                        boundIndexType = nri::IndexType::UINT16;
                    }
                }
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
                return;
            }
            if (draw.GeometryMode == VFXGeometryMode::Mesh) {
                if (!draw.MeshView || !draw.MeshView->IsValid() || draw.ParticleCount == 0u) return;
                boundQuadOrRibbonIB = nullptr;
                draw.MeshView->Bind(commands);
                draw.MeshView->Draw(commands, draw.ParticleCount);
                return;
            }
            if (draw.GeometryMode == VFXGeometryMode::Ribbon) {
                if (draw.RibbonIndexCount == 0u || !ribbonIndexBuffer.IsValid()) return;
                if (boundQuadOrRibbonIB != ribbonIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT32) {
                    commands.SetIndexBuffer(ribbonIndexBuffer, 0u, nri::IndexType::UINT32);
                    boundQuadOrRibbonIB = ribbonIndexBuffer.GetNative();
                    boundIndexType = nri::IndexType::UINT32;
                }
                commands.DrawIndexed(draw.RibbonIndexCount, 1u, draw.RibbonIndexOffset, 0, 0u);
                return;
            }
            if (draw.ParticleCount == 0u || !quadIndexBuffer.IsValid()) return;
            if (boundQuadOrRibbonIB != quadIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT16) {
                commands.SetIndexBuffer(quadIndexBuffer, 0u, nri::IndexType::UINT16);
                boundQuadOrRibbonIB = quadIndexBuffer.GetNative();
                boundIndexType = nri::IndexType::UINT16;
            }
            commands.DrawIndexed(6u, draw.ParticleCount, 0u, 0, 0u);
        }

} // namespace Kite::Passes::Detail
