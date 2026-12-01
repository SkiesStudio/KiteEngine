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
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite::Passes {

    inline std::filesystem::path FindSceneShaderPath(std::string_view shaderFileName) {
        const std::string fileName(shaderFileName);
        auto path = FileSystem::ResolveAssetPath("shaders/" + fileName);
        if (!path.empty() && FileSystem::Exists(path)) return path;

        path = FileSystem::ResolveAssetPath(fileName);
        if (!path.empty() && FileSystem::Exists(path)) return path;

        if (FileSystem::IsStrictPackageMode()) return {};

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
            const std::string fileName(shaderFileName);
            for (const auto& candidate : {
                     FileSystem::ResolveAssetPath("shaders/" + fileName),
                     PathFromUtf8("shaders/" + fileName),
                     FileSystem::ResolveAssetPath(fileName),
                     PathFromUtf8(fileName),
                 }) {
                if (!candidate.empty() && FileSystem::Exists(candidate)) {
                    outPath = candidate;
                    outSource = FileSystem::ReadTextFile(candidate);
                    break;
                }
            }
            if (outPath.empty()) {
                KITE_CORE_ERROR("{0}: Failed to locate {1}!", ownerLabel, shaderFileName);
                return false;
            }
            if (outSource.empty()) {
                KITE_CORE_ERROR("{0}: Failed to read {1}!", ownerLabel, shaderFileName);
                return false;
            }
            return true;
        }
        outSource = FileSystem::ReadTextFile(outPath);
        if (outSource.empty()) {
            KITE_CORE_ERROR("{0}: Failed to read {1}!", ownerLabel, shaderFileName);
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
                                        std::string_view diagnosticLabel,
                                        std::vector<RHI::RHIShaderMacro> macros = {},
                                        RHI::RHIShaderReflection* outReflection = nullptr) {
        RHI::RHIShaderCompileDesc desc;
        desc.Source = source;
        desc.SourcePath = PathToUtf8(sourcePath);
        if (sourcePath.has_parent_path()) {
            desc.IncludeDirs = { PathToUtf8(sourcePath.parent_path()) };
        }
        desc.EntryPoint = std::string(entryPoint);
        desc.Stage = stage;
        desc.HLSLVersion = "2021";
        desc.ShaderModel = "6_0";
        desc.Macros = std::move(macros);
        desc.Format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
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
            m_ActivePass.clear();
            m_Uniforms.clear();
            m_RenderingActive = false;
        }

        void SetContext(const RenderPassContext* context) { m_Context = context; }
        const RenderPassContext* GetContext() const { return m_Context; }
        const std::string& GetActivePass() const { return m_ActivePass; }

        bool PrepareUniform(const std::string& passName, size_t size) {
            if (!m_Context || !m_Context->View || !m_Context->Graph) return false;
            return RegisterUniform(passName, m_Context->View->PreparePassUniform(passName, size));
        }

        bool RegisterUniform(const std::string& passName, RHI::RHIBuffer* buffer) {
            if (!m_Context || !m_Context->Graph || !buffer || !buffer->GetCBV()) return false;
            if (!m_Context->Graph->DeclareRead(passName, buffer->GetCBV())) return false;
            m_Uniforms[passName] = buffer;
            return true;
        }

        bool BeginPass(std::string_view passName) {
            if (!m_Context || !m_Context->Graph || !m_Context->Commands) return false;
            if (m_Context->TimestampSink) m_Context->TimestampSink->OnEndGraphPass();
            if (m_Context->View && m_Context->View->Diagnostics().IsPassActive()) {
                m_Context->View->Diagnostics().EndPass();
            }
            m_ActivePass = std::string(passName);
            if (m_Context->Graph->BeginPass(passName, *m_Context->Commands)) {
                if (m_Context->TimestampSink) m_Context->TimestampSink->OnBeginGraphPass(passName);
                if (m_Context->View) m_Context->View->Diagnostics().BeginPass(m_ActivePass);
                return true;
            }
            if (m_Context->View) {
                m_Context->View->Diagnostics().AddError("graph_begin_failed:" + m_ActivePass + ":" + m_Context->Graph->GetError());
            }
            KITE_CORE_ERROR("PassRecorder::BeginPass('{0}') failed: {1}", m_ActivePass, m_Context->Graph->GetError());
            return false;
        }

        RHI::RHIBuffer& Uniform() const { return *m_Uniforms.at(m_ActivePass); }

        bool BindDescriptor(uint32_t setIndex, nri::DescriptorSet* set,
                            nri::BindPoint bindPoint = nri::BindPoint::GRAPHICS) const {
            if (!m_Context || !m_Context->Graph || !m_Context->Commands || !set) return false;
            if (!m_Context->Graph->DeclareDescriptorRead(set, *m_Context->Commands)) return false;
            RHI::RHIDescriptorPool::BindDescriptorSet(m_Context->Commands->GetNative(), setIndex, set, bindPoint);
            return m_Context->Commands->IsRecording();
        }

        void BeginRendering(const nri::RenderingDesc& desc) {
            if (m_Context && m_Context->Commands) {
                m_Context->Commands->BeginRendering(desc);
                m_RenderingActive = true;
            }
        }

        void EndRendering() {
            if (m_Context && m_Context->Commands && m_RenderingActive) {
                m_Context->Commands->EndRendering();
                m_RenderingActive = false;
            }
        }

    private:
        const RenderPassContext* m_Context = nullptr;
        std::string m_ActivePass;
        std::unordered_map<std::string, RHI::RHIBuffer*> m_Uniforms;
        bool m_RenderingActive = false;
    };

} // namespace Kite::Passes
