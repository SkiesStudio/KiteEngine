#pragma once

#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/JobSystem.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite::Passes {

    inline std::filesystem::path FindSceneShaderPath(std::string_view shaderFileName) {
        if (auto resolved = RHI::RHIShaderLibrary::Get().ResolveShaderPath(shaderFileName); !resolved.empty()) {
            return resolved;
        }
        return {};
    }

    inline bool LoadSceneShaderSource(std::string_view shaderFileName,
                                      std::filesystem::path& outPath,
                                      std::string& outSource,
                                      std::string_view ownerLabel) {
        RHI::LoadedShaderSource loaded;
        std::string error;
        if (!RHI::RHIShaderLibrary::Get().LoadShader(shaderFileName, loaded, &error)) {
            KITE_CORE_ERROR("{0}: Failed to load {1}: {2}", ownerLabel, shaderFileName, error);
            return false;
        }
        outPath = PathFromUtf8(loaded.VirtualPath);
        outSource = std::move(loaded.Source);
        return true;
    }

    inline bool CompileSceneShaderEntry(const RHI::RHIDevice& device,
                                        const std::string& source,
                                        const std::filesystem::path& sourcePath,
                                        std::string_view entryPoint,
                                        RHI::RHIShaderStage stage,
                                        RHI::RHIShaderBytecode& outBytecode,
                                        std::string_view diagnosticLabel,
                                        std::vector<RHI::RHIShaderMacro> macros = {},
                                        RHI::RHIShaderReflection* outReflection = nullptr,
                                        std::string_view shaderModel = "6_0") {
        RHI::RHIShaderCompileDesc desc;
        desc.Source = source;
        desc.SourcePath = PathToUtf8(sourcePath);
        if (sourcePath.has_parent_path()) {
            desc.IncludeDirs.push_back(PathToUtf8(sourcePath.parent_path()));
        }
        for (const auto& dir : RHI::RHIShaderLibrary::Get().GetIncludeDirectories()) {
            desc.IncludeDirs.push_back(dir);
        }
        desc.EntryPoint = std::string(entryPoint);
        desc.Stage = stage;
        desc.HLSLVersion = "2021";
        desc.ShaderModel = shaderModel.empty() ? "6_0" : std::string(shaderModel);
        desc.Macros = std::move(macros);
        desc.Format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        desc.EnableVulkanDXLayout = true;
        desc.VulkanTargetEnv = "vulkan1.3";
        desc.Optimization = true;

        const auto result = RHI::RHIShaderCompiler::Get().Compile(desc);
        if (!result.Success) {
            KITE_CORE_ERROR("{0} ({1}): {2}", diagnosticLabel, entryPoint, result.ErrorMessage);
            return false;
        }
        outBytecode = result.Bytecode;
        if (outReflection) {
            *outReflection = result.Reflection;
        }
        return true;
    }

    struct SceneShaderBatchItem {
        const std::string* Source = nullptr;
        std::filesystem::path SourcePath;
        std::string EntryPoint;
        RHI::RHIShaderStage Stage = RHI::RHIShaderStage::Vertex;
        std::string ShaderModel = "6_0";
        std::vector<RHI::RHIShaderMacro> Macros;
        RHI::RHIShaderBytecode* TargetBytecode = nullptr;
        std::string DiagnosticLabel;
        bool Optional = false;
    };

    inline bool CompileSceneShaderBatch(const RHI::RHIDevice& device,
                                        std::vector<SceneShaderBatchItem>& items) {
        if (items.empty()) {
            return true;
        }

        const auto format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const auto libIncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();

        std::vector<RHI::RHIShaderCompileDesc> descs(items.size());
        for (size_t i = 0; i < items.size(); ++i) {
            auto& d = descs[i];
            if (items[i].Source) {
                d.Source = *items[i].Source;
            }
            d.SourcePath = PathToUtf8(items[i].SourcePath);
            if (items[i].SourcePath.has_parent_path()) {
                d.IncludeDirs.push_back(PathToUtf8(items[i].SourcePath.parent_path()));
            }
            for (const auto& dir : libIncludeDirs) {
                d.IncludeDirs.push_back(dir);
            }
            d.EntryPoint = items[i].EntryPoint;
            d.Stage = items[i].Stage;
            d.HLSLVersion = "2021";
            d.ShaderModel = items[i].ShaderModel.empty() ? "6_0" : items[i].ShaderModel;
            d.Macros = items[i].Macros;
            d.Format = format;
            d.EnableVulkanDXLayout = true;
            d.VulkanTargetEnv = "vulkan1.3";
            d.Optimization = true;
        }

        std::vector<RHI::RHIShaderCompileResult> results(items.size());
        auto& compiler = RHI::RHIShaderCompiler::Get();
        const bool useParallel = items.size() > 1 &&
                                 JobSystem::IsInitialized() &&
                                 JobSystem::IsValidSchedulerContext() &&
                                 JobSystem::GetTotalThreadCount() > 1;
        if (useParallel) {
            JobSystem::ParallelFor(static_cast<u32>(items.size()), [&](u32 idx) {
                results[idx] = compiler.Compile(descs[idx]);
            }, 1u);
        } else {
            for (size_t idx = 0; idx < items.size(); ++idx) {
                results[idx] = compiler.Compile(descs[idx]);
            }
        }

        bool allRequiredSucceeded = true;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!results[i].Success || !results[i].Bytecode.IsValid()) {
                if (!items[i].Optional) {
                    KITE_CORE_ERROR("{0} ({1}): {2}", items[i].DiagnosticLabel, items[i].EntryPoint, results[i].ErrorMessage);
                    allRequiredSucceeded = false;
                }
                continue;
            }
            if (items[i].TargetBytecode) {
                *items[i].TargetBytecode = std::move(results[i].Bytecode);
            }
        }
        return allRequiredSucceeded;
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

    class PassRecorder {
    public:
        void Reset(const RenderPassContext* context = nullptr) {
            m_Context = context;
            m_ActiveCommandBuffer = context ? context->Commands : nullptr;
            m_ActivePass.clear();
            m_ActiveUniform = nullptr;
            m_Uniforms.clear();
            m_RenderingActive = false;
        }

        void SetContext(const RenderPassContext* context) {
            m_Context = context;
            if (!m_ActiveCommandBuffer && context) {
                m_ActiveCommandBuffer = context->Commands;
            }
        }
        const RenderPassContext* GetContext() const { return m_Context; }
        RHI::RHICommandBuffer& Commands() const {
            return m_ActiveCommandBuffer ? *m_ActiveCommandBuffer : *m_Context->Commands;
        }
        const std::string& GetActivePass() const { return m_ActivePass; }

        bool PrepareUniform(const std::string& passName, size_t size) {
            if (!m_Context || !m_Context->View || !m_Context->Graph) return false;
            return RegisterUniform(passName, m_Context->View->PreparePassUniform(passName, size));
        }

        bool RegisterUniform(const std::string& passName, RHI::RHIBuffer* buffer) {
            if (!m_Context || !m_Context->Graph || !buffer || !buffer->GetCBV()) return false;
            if (!m_Context->Graph->DeclareRead(passName, buffer->GetCBV())) return false;
            m_Uniforms[passName] = buffer;
            if (passName == m_ActivePass) {
                m_ActiveUniform = buffer;
            }
            return true;
        }

        bool BeginPass(std::string_view passName) {
            if (!m_Context || !m_Context->Graph || !m_Context->Commands) return false;
            m_ActivePass.assign(passName);
            m_ActiveUniform = nullptr;
            RHI::RHICommandBuffer* activeCmd = m_Context->Commands;
            if (m_Context->View) {
                if (auto* switched = m_Context->View->EnsureQueueForGraphPass(*m_Context->Graph, passName)) {
                    activeCmd = switched;
                } else {
                    m_Context->View->Diagnostics().AddError("queue_switch_failed:" + m_ActivePass);
                    KITE_CORE_ERROR("PassRecorder::BeginPass('{0}') queue switch failed", m_ActivePass);
                    return false;
                }
            }
            m_ActiveCommandBuffer = activeCmd;
            if (m_Context->Graph->BeginPass(passName, *activeCmd)) {
                const auto it = m_Uniforms.find(m_ActivePass);
                m_ActiveUniform = (it != m_Uniforms.end()) ? it->second : nullptr;
                return true;
            }
            if (m_Context->View) {
                m_Context->View->Diagnostics().AddError("graph_begin_failed:" + m_ActivePass + ":" + m_Context->Graph->GetError());
            }
            KITE_CORE_ERROR("PassRecorder::BeginPass('{0}') failed: {1}", m_ActivePass, m_Context->Graph->GetError());
            return false;
        }

        RHI::RHIBuffer& Uniform() const { return m_ActiveUniform ? *m_ActiveUniform : *m_Uniforms.at(m_ActivePass); }

        bool BindDescriptor(uint32_t setIndex, nri::DescriptorSet* set,
                            nri::BindPoint bindPoint = nri::BindPoint::GRAPHICS) const {
            if (!m_Context || !m_Context->Graph || !set) return false;
            auto* cmd = m_ActiveCommandBuffer ? m_ActiveCommandBuffer : m_Context->Commands;
            if (!cmd) return false;
            if (!m_Context->Graph->DeclareDescriptorRead(set, *cmd)) return false;
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd->GetNative(), setIndex, set, bindPoint);
            return cmd->IsRecording();
        }

        void BeginRendering(const nri::RenderingDesc& desc) {
            auto* cmd = m_ActiveCommandBuffer ? m_ActiveCommandBuffer : (m_Context ? m_Context->Commands : nullptr);
            if (cmd) {
                cmd->BeginRendering(desc);
                m_RenderingActive = true;
            }
        }

        void EndRendering() {
            auto* cmd = m_ActiveCommandBuffer ? m_ActiveCommandBuffer : (m_Context ? m_Context->Commands : nullptr);
            if (cmd && m_RenderingActive) {
                cmd->EndRendering();
                m_RenderingActive = false;
            }
        }

    private:
        const RenderPassContext* m_Context = nullptr;
        RHI::RHICommandBuffer* m_ActiveCommandBuffer = nullptr;
        std::string m_ActivePass;
        RHI::RHIBuffer* m_ActiveUniform = nullptr;
        std::unordered_map<std::string, RHI::RHIBuffer*> m_Uniforms;
        bool m_RenderingActive = false;
    };

} // namespace Kite::Passes
