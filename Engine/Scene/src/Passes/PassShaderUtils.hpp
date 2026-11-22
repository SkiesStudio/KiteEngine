#pragma once

#include "PassRecordOps.hpp"
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/ScenePassConstants.hpp>
#include <Axle/ViewContext.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle::Passes {

    inline std::filesystem::path FindSceneShaderPath(std::string_view shaderFileName) {
        const std::string fileName(shaderFileName);
        auto path = FileSystem::ResolveAssetPath("shaders/" + fileName);
        if (std::filesystem::exists(path)) return path;

        path = FileSystem::ResolveAssetPath(fileName);
        if (std::filesystem::exists(path)) return path;

        const std::vector<std::filesystem::path> roots = {
            std::filesystem::current_path(),
            std::filesystem::current_path().parent_path(),
            std::filesystem::current_path().parent_path().parent_path(),
            std::filesystem::current_path().parent_path().parent_path().parent_path(),
            std::filesystem::path(".."),
            std::filesystem::path("../.."),
            std::filesystem::path("../../.."),
            FileSystem::GetAssetDirectory(),
            FileSystem::GetAssetDirectory().parent_path()
        };

        const std::vector<std::filesystem::path> subdirs = {
            "Engine/Resources/Shaders",
            "Resources/Shaders",
            "shaders",
            FileSystem::GetAssetDirectory() / "shaders",
            "assets/shaders"
        };

        for (const auto& root : roots) {
            if (root.empty()) continue;
            for (const auto& sub : subdirs) {
                std::error_code ec;
                auto testPath = root / sub / fileName;
                if (std::filesystem::exists(testPath, ec) && !std::filesystem::is_directory(testPath, ec)) {
                    return testPath;
                }
            }
        }
        return {};
    }

    inline bool LoadSceneShaderSource(std::string_view shaderFileName,
                                      std::filesystem::path& outPath,
                                      std::string& outSource,
                                      std::string_view ownerLabel) {
        outPath = FindSceneShaderPath(shaderFileName);
        if (outPath.empty()) {
            AXLE_CORE_ERROR("{0}: Failed to locate {1}!", ownerLabel, shaderFileName);
            return false;
        }
        std::ifstream file(outPath);
        if (file.is_open()) {
            std::stringstream ss;
            ss << file.rdbuf();
            outSource = ss.str();
        }
        if (outSource.empty()) {
            AXLE_CORE_ERROR("{0}: Failed to read {1}!", ownerLabel, shaderFileName);
            return false;
        }
        return true;
    }

    inline bool CompileSceneShaderEntry(const RHI::RHIDevice& device,
                                        const std::string& source,
                                        const std::filesystem::path& sourcePath,
                                        std::string_view entryPoint,
                                        RHI::RHIShaderStage stage,
                                        RHI::RHIShaderBytecode& outBytecode,
                                        std::string_view diagnosticLabel) {
        RHI::RHIShaderCompileDesc desc;
        desc.Source = source;
        desc.SourcePath = PathToUtf8(sourcePath);
        desc.EntryPoint = std::string(entryPoint);
        desc.Stage = stage;
        desc.HLSLVersion = "2021";
        desc.ShaderModel = "6_0";
        desc.Format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        desc.Optimization = true;

        const auto result = RHI::RHIShaderCompiler::Get().Compile(desc);
        if (!result.Success) {
            AXLE_CORE_ERROR("{0} ({1}): {2}", diagnosticLabel, entryPoint, result.ErrorMessage);
            return false;
        }
        outBytecode = result.Bytecode;
        return true;
    }

    inline RHI::RHIGraphicsPipelineDesc BuildFullscreenGraphicsPipelineDesc(
        RHI::RHIPipelineLayout* layout,
        const RHI::RHIShaderBytecode& vs,
        const RHI::RHIShaderBytecode& ps,
        nri::Format colorFormat,
        RHI::RHIBlendAttachmentDesc blend = RHI::RHIBlendAttachmentDesc::Opaque()) {
        RHI::RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout;
        gfxDesc.Shaders = { vs, ps };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = false;
        gfxDesc.DepthStencil.DepthTestEnable = false;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::ALWAYS;
        gfxDesc.ColorAttachments = { blend };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        gfxDesc.VertexInput = RHI::RHIVertexInputDesc{};
        return gfxDesc;
    }

    struct StandalonePassOpState {
        std::string ActivePass;
        std::unordered_map<std::string, RHI::RHIBuffer*> Uniforms;
        bool RenderingActive = false;

        void Reset() {
            ActivePass.clear();
            Uniforms.clear();
            RenderingActive = false;
        }
    };

    inline bool PrepareStandaloneUniform(const RenderPassContext& context,
                                         StandalonePassOpState& state,
                                         const std::string& passName,
                                         size_t size) {
        if (!context.View || !context.Graph) return false;
        RHI::RHIBuffer* buffer = context.View->PreparePassUniform(passName, size);
        if (!buffer || !context.Graph->DeclareRead(passName, buffer->GetCBV())) return false;
        state.Uniforms[passName] = buffer;
        return true;
    }

    inline PassRecordOps MakeStandalonePassOps(const RenderPassContext& context, StandalonePassOpState& state) {
        return PassRecordOps{
            [&](std::string_view passName) -> bool {
                if (!context.Graph || !context.Commands) return false;
                state.ActivePass = std::string(passName);
                return context.Graph->BeginPass(passName, *context.Commands);
            },
            [&]() -> RHI::RHIBuffer& {
                return *state.Uniforms.at(state.ActivePass);
            },
            [&](uint32_t setIndex, nri::DescriptorSet* set, nri::BindPoint bindPoint) -> bool {
                if (!context.Graph || !context.Commands || !set) return false;
                if (!context.Graph->DeclareDescriptorRead(set, *context.Commands)) return false;
                RHI::RHIDescriptorPool::BindDescriptorSet(context.Commands->GetNative(), setIndex, set, bindPoint);
                return context.Commands->IsRecording();
            },
            [&](const nri::RenderingDesc& desc) {
                if (context.Commands) {
                    context.Commands->BeginRendering(desc);
                    state.RenderingActive = true;
                }
            },
            [&]() {
                if (context.Commands && state.RenderingActive) {
                    context.Commands->EndRendering();
                    state.RenderingActive = false;
                }
            }
        };
    }

} // namespace Axle::Passes
