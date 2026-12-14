#pragma once

#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Path.hpp>
#include <atomic>
#include <sstream>
#include <algorithm>
#include <regex>


namespace Kite::Detail {

        inline void ConfigureCustomRasterAndVertexInput(const CustomReadyGeneration& generation,
                                                 Kite::CullMode cullMode,
                                                 bool reverseWinding,
                                                 bool skinned,
                                                 RHI::RHIGraphicsPipelineDesc& gfxDesc,
                                                 bool indirectInstanceStream = false) {
            using namespace RHI;
            gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
            if (cullMode == Kite::CullMode::Back) {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            } else if (cullMode == Kite::CullMode::Front) {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            } else {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            }
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;

            if (skinned) {
                gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
            } else {
                RHIVertexInputDesc inputDesc;
                const uint32_t stride = generation.BindingPlan.VertexInput.Stride > 0
                    ? generation.BindingPlan.VertexInput.Stride
                    : static_cast<uint32_t>(sizeof(RHIVertex3D));
                inputDesc.Streams.push_back({ 0, static_cast<uint16_t>(stride), nri::VertexStreamStepRate::PER_VERTEX });

                if (!generation.BindingPlan.VertexInput.Attributes.empty()) {
                    for (const auto& attr : generation.BindingPlan.VertexInput.Attributes) {
                        inputDesc.Attributes.push_back({
                            attr.SemanticName,
                            attr.SemanticIndex,
                            attr.BackendLocation,
                            attr.Offset,
                            attr.Format,
                            static_cast<uint16_t>(attr.InputSlot)
                        });
                    }
                } else {
                    inputDesc = VertexLayoutContract::GetCanonicalVertexInputDesc();
                }
                if (indirectInstanceStream) {
                    uint32_t nextLoc = 0u;
                    for (const auto& attr : inputDesc.Attributes) {
                        nextLoc = std::max(nextLoc, attr.Location + 1u);
                    }
                    inputDesc.Streams.push_back({ 1, sizeof(uint32_t), nri::VertexStreamStepRate::PER_INSTANCE });
                    inputDesc.Attributes.push_back({
                        "TEXCOORD", 8u, nextLoc, 0u, nri::Format::R32_UINT, 1u
                    });
                }
                gfxDesc.VertexInput = std::move(inputDesc);
            }
        }

} // namespace Kite::Detail

namespace Kite {


    struct MaterialGraphCacheEntry {
        std::string LastAttemptFingerprint;
        std::string LastCompiledSemanticFingerprint;
        uint64_t LastIdentity = 0;
        uint64_t LastDeviceEpoch = 0;
        std::unique_ptr<MaterialGraphRuntime> Runtime;
        std::shared_ptr<const MaterialGraphReadyGeneration> ReadyGeneration;
        std::string Diagnostic;
        std::vector<std::filesystem::path> Dependencies;
    };

    struct PendingAsyncMaterialCompile {
        CustomProgramKey Key{};
        std::string CandidateFingerprint;
        std::string SemanticFingerprint;
        std::string FpCacheKey;
        MaterialGraphDocument Document{};
        MaterialGraphTarget Target{};
        std::filesystem::path ResolvedNativePath;
        bool HasPublished = false;
        uint64_t Epoch = 0ull;
        std::shared_ptr<CompiledMaterialGraphProgram> CompiledProgram;
        std::shared_ptr<MaterialGraphDiagnostic> AsyncDiagnostic;
        std::shared_ptr<std::atomic<bool>> Success;
        bool InlineCompleted = false;
        JobHandle Handle;
    };

} // namespace Kite
