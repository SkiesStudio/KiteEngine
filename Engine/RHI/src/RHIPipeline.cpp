#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>

#include <cstring>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <Kite/RHI/RHIFaultInjection.hpp>

namespace Kite::RHI {

    // =========================================================================
    // RHIPipelineLayout Implementation
    // =========================================================================

    RHIPipelineLayout::~RHIPipelineLayout() {
        Shutdown();
    }

    RHIPipelineLayout::RHIPipelineLayout(RHIPipelineLayout&& other) noexcept
        : m_Layout(other.m_Layout)
        , m_Lease(std::move(other.m_Lease))
        , m_RootRegisterSpace(other.m_RootRegisterSpace)
        , m_RootConstants(std::move(other.m_RootConstants))
        , m_DescriptorSets(std::move(other.m_DescriptorSets))
        , m_DescriptorRanges(std::move(other.m_DescriptorRanges))
    {
        other.m_Layout = nullptr;
        other.m_RootRegisterSpace = 0;
    }

    RHIPipelineLayout& RHIPipelineLayout::operator=(RHIPipelineLayout&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_Lease = std::move(other.m_Lease);
            m_Layout = other.m_Layout;
            m_RootRegisterSpace = other.m_RootRegisterSpace;
            m_RootConstants = std::move(other.m_RootConstants);
            m_DescriptorSets = std::move(other.m_DescriptorSets);
            m_DescriptorRanges = std::move(other.m_DescriptorRanges);
            other.m_Layout = nullptr;
            other.m_RootRegisterSpace = 0;
        }
        return *this;
    }

    bool RHIPipelineLayout::Init(const nri::PipelineLayoutDesc& desc) {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) return false;
        const auto& core = device.GetNRICore();
        const auto& limits = core.GetDeviceDesc(*device.GetNRIDevice()).pipelineLayout;
        if ((desc.rootConstantNum && !desc.rootConstants) || (desc.rootDescriptorNum && !desc.rootDescriptors) ||
            (desc.rootSamplerNum && !desc.rootSamplers) || (desc.descriptorSetNum && !desc.descriptorSets) ||
            desc.descriptorSetNum > limits.descriptorSetMaxNum || desc.rootDescriptorNum > limits.rootDescriptorMaxNum ||
            desc.rootSamplerNum > limits.rootSamplerMaxNum || desc.rootConstantNum > limits.rootConstantMaxSize / 4) return false;
        uint64_t bytes = 0;
        for (uint32_t i = 0; i < desc.rootConstantNum; ++i) {
            if (!desc.rootConstants[i].size || desc.rootConstants[i].size % 4) return false;
            bytes += desc.rootConstants[i].size;
        }
        if (bytes > limits.rootConstantMaxSize) return false;
        RHIPipelineLayout candidate;
        candidate.m_RootRegisterSpace = desc.rootRegisterSpace;
        if (desc.rootConstantNum) candidate.m_RootConstants.assign(desc.rootConstants, desc.rootConstants + desc.rootConstantNum);
        if (desc.descriptorSetNum) candidate.m_DescriptorSets.assign(desc.descriptorSets, desc.descriptorSets + desc.descriptorSetNum);
        candidate.m_DescriptorRanges.resize(desc.descriptorSetNum);
        for (uint32_t i = 0; i < desc.descriptorSetNum; ++i) {
            auto& set = candidate.m_DescriptorSets[i];
            if (set.rangeNum && !set.ranges) return false;
            if (set.rangeNum) candidate.m_DescriptorRanges[i].assign(set.ranges, set.ranges + set.rangeNum);
            set.ranges = candidate.m_DescriptorRanges[i].data();
        }
        const auto result = ScopedRHIFault::Invoke("CreatePipelineLayout", [&] { return core.CreatePipelineLayout(*device.GetNRIDevice(), desc, candidate.m_Layout); });
        if (result != nri::Result::SUCCESS || !candidate.m_Layout) return false;
        const auto functions = core; auto layout = candidate.m_Layout;
        candidate.m_Lease = device.GetResources().Publish(RHIResourceKind::Layout, "PipelineLayout", {layout},
            [functions, layout] { functions.DestroyPipelineLayout(layout); });
        if (!candidate.m_Lease.IsLive()) return false;
        *this = std::move(candidate);
        return true;
    }

    bool RHIPipelineLayout::Init(const RHIAutoPipelineLayout& autoLayout) {
        nri::PipelineLayoutDesc desc = autoLayout.GetDesc();
        return Init(desc);
    }

    void RHIPipelineLayout::Shutdown() {
        if (m_Lease) { m_Lease.Reset(); m_Layout = nullptr; }
        else if (m_Layout) {
            auto& rhiDevice = RHIDevice::Get();
            if (rhiDevice.IsNativeReady()) {
                auto core = rhiDevice.GetNRICore(); auto layout = m_Layout;
                rhiDevice.ReleaseNative([core, layout] { core.DestroyPipelineLayout(layout); });
            }
            m_Layout = nullptr;
        }
        m_RootConstants.clear();
        m_DescriptorSets.clear();
        m_DescriptorRanges.clear();
        m_RootRegisterSpace = 0;
    }

    // =========================================================================
    // 64-bit Fast PSO Hashing Functions
    // =========================================================================

    uint64_t Hash64Bytes(const void* data, size_t size, uint64_t seed) {
        if (!data || size == 0) return seed;
        const uint8_t* ptr = static_cast<const uint8_t*>(data);
        uint64_t hash = seed;
        for (size_t i = 0; i < size; ++i) {
            hash ^= static_cast<uint64_t>(ptr[i]);
            hash *= 0x100000001b3ULL; // FNV-1a 64-bit prime
        }
        return hash;
    }

    void HashCombine64(uint64_t& seed, uint64_t value) {
        seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    }

    uint64_t ComputeGraphicsPipelineHash(const RHIGraphicsPipelineDesc& desc) {
        uint64_t hash = 0xcbf29ce484222325ULL;

        // 1. Pipeline Layout
        uint64_t layoutPtr = desc.Layout ? reinterpret_cast<uint64_t>(desc.Layout->GetNative()) : 0ULL;
        HashCombine64(hash, layoutPtr);

        // 2. Shaders
        HashCombine64(hash, static_cast<uint64_t>(desc.Shaders.size()));
        for (const auto& shader : desc.Shaders) {
            HashCombine64(hash, static_cast<uint64_t>(shader.Stage));
            HashCombine64(hash, static_cast<uint64_t>(shader.Format));
            HashCombine64(hash, shader.GetBytecodeHash());
            HashCombine64(hash, Hash64Bytes(shader.EntryPoint.data(), shader.EntryPoint.size()));
        }

        // 3. Rasterizer State
        HashCombine64(hash, static_cast<uint64_t>(desc.Rasterizer.FillMode));
        HashCombine64(hash, static_cast<uint64_t>(desc.Rasterizer.CullMode));
        HashCombine64(hash, desc.Rasterizer.FrontCounterClockwise ? 1ULL : 0ULL);
        HashCombine64(hash, desc.Rasterizer.DepthClamp ? 1ULL : 0ULL);
        HashCombine64(hash, Hash64Bytes(&desc.Rasterizer.DepthBias, sizeof(desc.Rasterizer.DepthBias)));
        HashCombine64(hash, desc.Rasterizer.LineSmoothing ? 1ULL : 0ULL);
        HashCombine64(hash, desc.Rasterizer.ConservativeRaster ? 1ULL : 0ULL);

        // 4. Depth-Stencil State
        HashCombine64(hash, desc.DepthStencil.DepthTestEnable ? 1ULL : 0ULL);
        HashCombine64(hash, desc.DepthStencil.DepthWriteEnable ? 1ULL : 0ULL);
        HashCombine64(hash, static_cast<uint64_t>(desc.DepthStencil.DepthCompareOp));
        HashCombine64(hash, desc.DepthStencil.DepthBoundsTest ? 1ULL : 0ULL);
        HashCombine64(hash, desc.DepthStencil.StencilEnable ? 1ULL : 0ULL);
        HashCombine64(hash, static_cast<uint64_t>(desc.DepthStencil.DepthStencilFormat));

        // 5. Input Assembly
        HashCombine64(hash, static_cast<uint64_t>(desc.InputAssembly.Topology));
        HashCombine64(hash, static_cast<uint64_t>(desc.InputAssembly.PrimitiveRestart));
        HashCombine64(hash, static_cast<uint64_t>(desc.InputAssembly.TessControlPointNum));

        // 6. Color Attachments & Blend States
        HashCombine64(hash, static_cast<uint64_t>(desc.ColorAttachments.size()));
        for (const auto& ca : desc.ColorAttachments) {
            HashCombine64(hash, ca.BlendEnabled ? 1ULL : 0ULL);
            HashCombine64(hash, static_cast<uint64_t>(ca.SrcColor));
            HashCombine64(hash, static_cast<uint64_t>(ca.DstColor));
            HashCombine64(hash, static_cast<uint64_t>(ca.ColorOp));
            HashCombine64(hash, static_cast<uint64_t>(ca.SrcAlpha));
            HashCombine64(hash, static_cast<uint64_t>(ca.DstAlpha));
            HashCombine64(hash, static_cast<uint64_t>(ca.AlphaOp));
            HashCombine64(hash, static_cast<uint64_t>(ca.ColorWriteMask));
        }

        HashCombine64(hash, static_cast<uint64_t>(desc.ColorAttachmentFormats.size()));
        for (const auto& fmt : desc.ColorAttachmentFormats) {
            HashCombine64(hash, static_cast<uint64_t>(fmt));
        }

        // 7. Multisample
        HashCombine64(hash, static_cast<uint64_t>(desc.SampleCount));

        // 8. Vertex Input Attributes & Streams
        HashCombine64(hash, static_cast<uint64_t>(desc.VertexInput.Attributes.size()));
        for (const auto& attr : desc.VertexInput.Attributes) {
            HashCombine64(hash, Hash64Bytes(attr.SemanticName.data(), attr.SemanticName.size()));
            HashCombine64(hash, static_cast<uint64_t>(attr.SemanticIndex));
            HashCombine64(hash, static_cast<uint64_t>(attr.Location));
            HashCombine64(hash, static_cast<uint64_t>(attr.Offset));
            HashCombine64(hash, static_cast<uint64_t>(attr.Format));
            HashCombine64(hash, static_cast<uint64_t>(attr.StreamIndex));
        }

        HashCombine64(hash, static_cast<uint64_t>(desc.VertexInput.Streams.size()));
        for (const auto& stream : desc.VertexInput.Streams) {
            HashCombine64(hash, static_cast<uint64_t>(stream.BindingSlot));
            HashCombine64(hash, static_cast<uint64_t>(stream.Stride));
            HashCombine64(hash, static_cast<uint64_t>(stream.StepRate));
        }

        return hash;
    }

    uint64_t ComputeComputePipelineHash(const RHIComputePipelineDesc& desc) {
        uint64_t hash = 0xcbf29ce484222325ULL;

        // 1. Pipeline Layout
        uint64_t layoutPtr = desc.Layout ? reinterpret_cast<uint64_t>(desc.Layout->GetNative()) : 0ULL;
        HashCombine64(hash, layoutPtr);

        // 2. Compute Shader
        HashCombine64(hash, static_cast<uint64_t>(desc.ComputeShader.Stage));
        HashCombine64(hash, static_cast<uint64_t>(desc.ComputeShader.Format));
        HashCombine64(hash, desc.ComputeShader.GetBytecodeHash());
        HashCombine64(hash, Hash64Bytes(desc.ComputeShader.EntryPoint.data(), desc.ComputeShader.EntryPoint.size()));

        return hash;
    }

    // =========================================================================
    // Native Pipeline Creation Helpers (Shared by Sync & Async Paths)
    // =========================================================================
    namespace {
        bool ValidateGraphicsPipelineDesc(RHIDevice& rhiDevice, const RHIGraphicsPipelineDesc& desc) {
            if (!desc.Layout || !desc.Layout->IsValid() || desc.Shaders.empty() || desc.Shaders.size() > UINT32_MAX ||
                desc.VertexInput.Attributes.size() > UINT8_MAX || desc.VertexInput.Streams.size() > UINT8_MAX ||
                desc.ColorAttachmentFormats.size() > 8 || desc.ColorAttachments.size() > 8 ||
                (!desc.ColorAttachments.empty() && desc.ColorAttachments.size() != desc.ColorAttachmentFormats.size()) ||
                (desc.SampleCount != 1 && desc.SampleCount != 2 && desc.SampleCount != 4 && desc.SampleCount != 8)) {
                return false;
            }
            for (const auto& shader : desc.Shaders) {
                if (!shader.GetData() || !shader.GetSize()) return false;
            }

            auto* nativeDevice = rhiDevice.GetNRIDevice();
            if (!nativeDevice) return false;
            const auto& nriCore = rhiDevice.GetNRICore();
            const auto& limits = nriCore.GetDeviceDesc(*nativeDevice);
            const auto countStage = [&](RHIShaderStage stage) {
                return std::count_if(desc.Shaders.begin(), desc.Shaders.end(),
                    [stage](const auto& shader) { return shader.Stage == stage; });
            };
            const auto meshStages = countStage(RHIShaderStage::Mesh);
            const auto taskStages = countStage(RHIShaderStage::Task);
            const bool isMeshPipeline = meshStages != 0 || taskStages != 0;
            if (isMeshPipeline) {
                const auto fragmentStages = countStage(RHIShaderStage::Fragment);
                if (meshStages != 1 || taskStages > 1 || fragmentStages > 1 ||
                    static_cast<size_t>(meshStages + taskStages + fragmentStages) != desc.Shaders.size() ||
                    !rhiDevice.GetCapabilities().SupportsMeshShaderInterface) {
                    KITE_CORE_ERROR("RHIPipelineCache: Invalid or unsupported Task/Mesh graphics pipeline configuration!");
                    return false;
                }
                if (!desc.VertexInput.Attributes.empty() || !desc.VertexInput.Streams.empty()) {
                    KITE_CORE_ERROR("RHIPipelineCache: Task/Mesh graphics pipeline must not declare VertexInput attributes or streams!");
                    return false;
                }
            }
            if ((!isMeshPipeline &&
                 (desc.VertexInput.Attributes.size() > limits.shaderStage.vertex.attributeMaxNum ||
                  desc.VertexInput.Streams.size() > limits.shaderStage.vertex.streamMaxNum)) ||
                desc.ColorAttachmentFormats.size() > limits.shaderStage.fragment.attachmentMaxNum) {
                return false;
            }
            auto supports = [&](nri::Format format, nri::FormatSupportBits usage) {
                if (format <= nri::Format::UNKNOWN || format >= nri::Format::MAX_NUM) return false;
                if (desc.SampleCount == 2) usage |= nri::FormatSupportBits::MULTISAMPLE_2X;
                if (desc.SampleCount == 4) usage |= nri::FormatSupportBits::MULTISAMPLE_4X;
                if (desc.SampleCount == 8) usage |= nri::FormatSupportBits::MULTISAMPLE_8X;
                return (static_cast<uint32_t>(rhiDevice.GetTextureFormatSupport(format)) & static_cast<uint32_t>(usage)) == static_cast<uint32_t>(usage);
            };
            for (size_t i = 0; i < desc.ColorAttachmentFormats.size(); ++i) {
                auto usage = nri::FormatSupportBits::COLOR_ATTACHMENT;
                if (i < desc.ColorAttachments.size() && desc.ColorAttachments[i].BlendEnabled) usage |= nri::FormatSupportBits::BLEND;
                if (!supports(desc.ColorAttachmentFormats[i], usage)) return false;
            }
            if ((desc.DepthStencil.DepthTestEnable || desc.DepthStencil.DepthWriteEnable || desc.DepthStencil.StencilEnable) &&
                !supports(desc.DepthStencil.DepthStencilFormat, nri::FormatSupportBits::DEPTH_STENCIL_ATTACHMENT)) {
                return false;
            }
            for (const auto& attribute : desc.VertexInput.Attributes) {
                if (attribute.StreamIndex >= desc.VertexInput.Streams.size() || attribute.Format <= nri::Format::UNKNOWN ||
                    attribute.Format >= nri::Format::MAX_NUM ||
                    !(nriCore.GetFormatSupport(*nativeDevice, attribute.Format) & nri::FormatSupportBits::VERTEX_BUFFER)) {
                    return false;
                }
            }
            return true;
        }

        nri::Pipeline* CreateNativeGraphicsPipeline(nri::Device* nativeDevice,
                                                    const nri::CoreInterface& nriCore,
                                                    nri::PipelineCache* driverCache,
                                                    const RHIGraphicsPipelineDesc& desc,
                                                    nri::PipelineLayout* nativeLayout,
                                                    bool invokeFaultInjection) {
            if (!nativeDevice || !nativeLayout) return nullptr;

            std::vector<nri::ShaderDesc> nriShaders;
            nriShaders.reserve(desc.Shaders.size());
            for (const auto& s : desc.Shaders) {
                nriShaders.push_back(s.ToNRIShaderDesc());
            }

            nri::RasterizationDesc raster = {};
            raster.fillMode = desc.Rasterizer.FillMode;
            raster.cullMode = desc.Rasterizer.CullMode;
            raster.frontCounterClockwise = desc.Rasterizer.FrontCounterClockwise;
            raster.depthClamp = desc.Rasterizer.DepthClamp;
            raster.depthBias = desc.Rasterizer.DepthBias;
            raster.lineSmoothing = desc.Rasterizer.LineSmoothing;
            raster.conservativeRaster = desc.Rasterizer.ConservativeRaster;

            nri::InputAssemblyDesc ia = {};
            ia.topology = desc.InputAssembly.Topology;
            ia.primitiveRestart = desc.InputAssembly.PrimitiveRestart;
            ia.tessControlPointNum = desc.InputAssembly.TessControlPointNum;

            nri::OutputMergerDesc om = {};
            om.depth.compareOp = desc.DepthStencil.DepthTestEnable ? desc.DepthStencil.DepthCompareOp : nri::CompareOp::NONE;
            om.depth.write = desc.DepthStencil.DepthWriteEnable;
            om.depth.boundsTest = desc.DepthStencil.DepthBoundsTest;
            om.depthStencilFormat = (desc.DepthStencil.DepthTestEnable || desc.DepthStencil.DepthWriteEnable || desc.DepthStencil.StencilEnable)
                ? desc.DepthStencil.DepthStencilFormat : nri::Format::UNKNOWN;

            std::vector<nri::ColorAttachmentDesc> nriColors;
            size_t colorCount = desc.ColorAttachments.size();
            if (colorCount == 0 && !desc.ColorAttachmentFormats.empty()) {
                colorCount = desc.ColorAttachmentFormats.size();
            }
            nriColors.reserve(colorCount);
            for (size_t i = 0; i < colorCount; ++i) {
                nri::ColorAttachmentDesc cad = {};
                cad.format = (i < desc.ColorAttachmentFormats.size()) ? desc.ColorAttachmentFormats[i] : nri::Format::RGBA8_UNORM;
                if (i < desc.ColorAttachments.size()) {
                    const auto& ca = desc.ColorAttachments[i];
                    cad.blendEnabled = ca.BlendEnabled;
                    cad.colorBlend = {
                        ca.BlendEnabled ? ca.SrcColor : nri::BlendFactor::ONE,
                        ca.BlendEnabled ? ca.DstColor : nri::BlendFactor::ZERO,
                        ca.BlendEnabled ? ca.ColorOp : nri::BlendOp::ADD
                    };
                    cad.alphaBlend = {
                        ca.BlendEnabled ? ca.SrcAlpha : nri::BlendFactor::ONE,
                        ca.BlendEnabled ? ca.DstAlpha : nri::BlendFactor::ZERO,
                        ca.BlendEnabled ? ca.AlphaOp : nri::BlendOp::ADD
                    };
                    cad.colorWriteMask = ca.ColorWriteMask;
                } else {
                    cad.blendEnabled = false;
                    cad.colorBlend = { nri::BlendFactor::ONE, nri::BlendFactor::ZERO, nri::BlendOp::ADD };
                    cad.alphaBlend = { nri::BlendFactor::ONE, nri::BlendFactor::ZERO, nri::BlendOp::ADD };
                    cad.colorWriteMask = nri::ColorWriteBits::RGBA;
                }
                nriColors.push_back(cad);
            }
            om.colors = nriColors.empty() ? nullptr : nriColors.data();
            om.colorNum = static_cast<uint32_t>(nriColors.size());

            nri::VertexInputDesc vi = {};
            std::vector<nri::VertexAttributeDesc> nriAttrs;
            std::vector<nri::VertexStreamDesc> nriStreams;
            if (!desc.VertexInput.Attributes.empty() || !desc.VertexInput.Streams.empty()) {
                nriAttrs.reserve(desc.VertexInput.Attributes.size());
                for (const auto& attr : desc.VertexInput.Attributes) {
                    nri::VertexAttributeDesc vad = {};
                    vad.d3d.semanticName = attr.SemanticName.c_str();
                    vad.d3d.semanticIndex = attr.SemanticIndex;
                    vad.vk.location = attr.Location;
                    vad.offset = attr.Offset;
                    vad.format = attr.Format;
                    vad.streamIndex = attr.StreamIndex;
                    nriAttrs.push_back(vad);
                }
                vi.attributes = nriAttrs.data();
                vi.attributeNum = static_cast<uint8_t>(nriAttrs.size());

                nriStreams.reserve(desc.VertexInput.Streams.size());
                for (const auto& stream : desc.VertexInput.Streams) {
                    nri::VertexStreamDesc vsd = {};
                    vsd.bindingSlot = stream.BindingSlot;
                    vsd.stride = stream.Stride;
                    vsd.stepRate = stream.StepRate;
                    nriStreams.push_back(vsd);
                }
                vi.streams = nriStreams.data();
                vi.streamNum = static_cast<uint8_t>(nriStreams.size());
            }

            nri::MultisampleDesc ms = {};
            ms.sampleNum = (desc.SampleCount > 0) ? desc.SampleCount : 1;
            ms.sampleMask = nri::ALL;

            nri::GraphicsPipelineDesc pipelineDesc = {};
            pipelineDesc.pipelineLayout = nativeLayout;
            pipelineDesc.shaders = nriShaders.data();
            pipelineDesc.shaderNum = static_cast<uint32_t>(nriShaders.size());
            pipelineDesc.rasterization = raster;
            pipelineDesc.inputAssembly = ia;
            pipelineDesc.outputMerger = om;
            pipelineDesc.multisample = &ms;
            if (!nriAttrs.empty() || !nriStreams.empty()) {
                pipelineDesc.vertexInput = &vi;
            }
            pipelineDesc.cache = driverCache;

            nri::Pipeline* newPipeline = nullptr;
            const nri::Result res = invokeFaultInjection
                ? ScopedRHIFault::Invoke("CreateGraphicsPipeline", [&] { return nriCore.CreateGraphicsPipeline(*nativeDevice, pipelineDesc, newPipeline); })
                : nriCore.CreateGraphicsPipeline(*nativeDevice, pipelineDesc, newPipeline);
            if (res != nri::Result::SUCCESS || !newPipeline) {
                if (newPipeline) {
                    nriCore.DestroyPipeline(newPipeline);
                }
                KITE_CORE_ERROR("RHIPipelineCache: CreateGraphicsPipeline failed with code {0}!", static_cast<uint32_t>(res));
                return nullptr;
            }
            return newPipeline;
        }

        nri::Pipeline* CreateNativeComputePipeline(nri::Device* nativeDevice,
                                                   const nri::CoreInterface& nriCore,
                                                   nri::PipelineCache* driverCache,
                                                   const RHIComputePipelineDesc& desc,
                                                   nri::PipelineLayout* nativeLayout,
                                                   bool invokeFaultInjection) {
            if (!nativeDevice || !nativeLayout) return nullptr;
            nri::ComputePipelineDesc compDesc = {};
            compDesc.pipelineLayout = nativeLayout;
            compDesc.shader = desc.ComputeShader.ToNRIShaderDesc();
            compDesc.cache = driverCache;

            nri::Pipeline* newPipeline = nullptr;
            const nri::Result res = invokeFaultInjection
                ? ScopedRHIFault::Invoke("CreateComputePipeline", [&] { return nriCore.CreateComputePipeline(*nativeDevice, compDesc, newPipeline); })
                : nriCore.CreateComputePipeline(*nativeDevice, compDesc, newPipeline);
            if (res != nri::Result::SUCCESS || !newPipeline) {
                if (newPipeline) {
                    nriCore.DestroyPipeline(newPipeline);
                }
                KITE_CORE_ERROR("RHIPipelineCache: CreateComputePipeline failed with code {0}!", static_cast<uint32_t>(res));
                return nullptr;
            }
            return newPipeline;
        }
    } // namespace

    // =========================================================================
    // RHIPipelineCache Implementation (LRU)
    // =========================================================================

    RHIPipelineCache& RHIPipelineCache::Get() {
        static RHIPipelineCache s_Instance;
        return s_Instance;
    }

    RHIPipelineCache::RHIPipelineCache(size_t maxCapacity)
        : m_MaxCapacity(maxCapacity)
    {
    }

    RHIPipelineCache::~RHIPipelineCache() {
        Clear();
    }

    void RHIPipelineCache::SetMaxCapacity(size_t capacity) {
        m_MaxCapacity = capacity;
        auto& rhiDevice = RHIDevice::Get();
        const auto& nriCore = rhiDevice.GetNRICore();

        if (rhiDevice.IsNativeReady() && m_LRUList.size() > m_MaxCapacity) {
            rhiDevice.WaitIdle();
        }

        while (m_LRUList.size() > m_MaxCapacity) {
            const auto& victim = m_LRUList.back();
            m_Lookup.erase(victim.Hash);
            m_LRUList.pop_back();
        }
    }

    bool RHIPipelineCache::Contains(uint64_t hash) const {
        return m_Lookup.find(hash) != m_Lookup.end();
    }

    size_t RHIPipelineCache::InvalidateByShaders(const std::vector<std::string>& modifiedShaderNames) {
        if (modifiedShaderNames.empty() || m_LRUList.empty()) {
            return 0;
        }
        auto normalizeKey = [](std::string_view raw) -> std::string {
            std::string s = std::filesystem::path(raw).filename().generic_string();
            for (char& ch : s) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return s;
        };
        std::vector<std::string> targets;
        targets.reserve(modifiedShaderNames.size());
        for (const auto& name : modifiedShaderNames) {
            std::string key = normalizeKey(name);
            if (!key.empty()) {
                targets.push_back(std::move(key));
            }
        }
        if (targets.empty()) {
            return 0;
        }

        size_t evicted = 0;
        for (auto it = m_LRUList.begin(); it != m_LRUList.end(); ) {
            bool matches = false;
            for (const auto& shaderName : it->ShaderNames) {
                const std::string key = normalizeKey(shaderName);
                if (!key.empty() && std::find(targets.begin(), targets.end(), key) != targets.end()) {
                    matches = true;
                    break;
                }
            }
            if (matches) {
                m_Lookup.erase(it->Hash);
                it = m_LRUList.erase(it);
                ++evicted;
            } else {
                ++it;
            }
        }
        return evicted;
    }

    void RHIPipelineCache::Clear() {
        WaitForAsyncPipelines();
        std::vector<CompletedAsyncPipeline> leftover;
        {
            std::lock_guard lock(m_AsyncMutex);
            leftover.swap(m_CompletedQueue);
            m_InFlightHashes.clear();
        }
        auto& rhiDevice = RHIDevice::Get();
        if (rhiDevice.IsNativeReady() && rhiDevice.GetNRICore().DestroyPipeline) {
            const uint64_t currentEpoch = rhiDevice.GetEpoch();
            const auto& nriCore = rhiDevice.GetNRICore();
            for (const auto& item : leftover) {
                if (item.Pipeline && item.DeviceEpoch == currentEpoch) {
                    nriCore.DestroyPipeline(item.Pipeline);
                }
            }
        }
        m_LRUList.clear();
        m_Lookup.clear();
    }

    uint32_t RHIPipelineCache::FlushCompletedAsyncPipelines() {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.IsOwnerThread()) return 0u;

        std::vector<CompletedAsyncPipeline> completed;
        {
            std::lock_guard lock(m_AsyncMutex);
            if (m_CompletedQueue.empty()) return 0u;
            completed.swap(m_CompletedQueue);
        }

        const bool deviceReady = rhiDevice.IsNativeReady();
        const bool canCreate = rhiDevice.CanCreateResources();
        const uint64_t currentEpoch = rhiDevice.GetEpoch();
        const auto nriCore = rhiDevice.GetNRICore();
        uint32_t promoted = 0u;

        for (auto& item : completed) {
            {
                std::lock_guard lock(m_AsyncMutex);
                m_InFlightHashes.erase(item.Hash);
            }
            if (!item.Pipeline) continue;
            if (!deviceReady || !canCreate || item.DeviceEpoch != currentEpoch || !item.LayoutLease.IsLive() || !m_MaxCapacity) {
                if (deviceReady && item.DeviceEpoch == currentEpoch && nriCore.DestroyPipeline) {
                    nriCore.DestroyPipeline(item.Pipeline);
                }
                continue;
            }

            auto existing = m_Lookup.find(item.Hash);
            if (existing != m_Lookup.end() && existing->second->Lease.IsLive()) {
                if (nriCore.DestroyPipeline) nriCore.DestroyPipeline(item.Pipeline);
                continue;
            }
            if (existing != m_Lookup.end()) {
                m_LRUList.erase(existing->second);
                m_Lookup.erase(existing);
            }

            if (m_LRUList.size() >= m_MaxCapacity) {
                const auto& victim = m_LRUList.back();
                m_Lookup.erase(victim.Hash);
                m_LRUList.pop_back();
            }

            PipelineEntry entry;
            entry.Hash = item.Hash;
            entry.Pipeline = item.Pipeline;
            entry.IsCompute = item.IsCompute;
            entry.ShaderNames = std::move(item.ShaderNames);
            nri::Pipeline* nativePipeline = item.Pipeline;
            entry.Lease = rhiDevice.GetResources().Publish(RHIResourceKind::Pipeline, "Pipeline", {nativePipeline},
                [nriCore, nativePipeline] { nriCore.DestroyPipeline(nativePipeline); }, {item.LayoutLease});
            if (!entry.Lease.IsLive()) {
                if (nriCore.DestroyPipeline) nriCore.DestroyPipeline(nativePipeline);
                continue;
            }

            m_LRUList.push_front(std::move(entry));
            m_Lookup[item.Hash] = m_LRUList.begin();
            {
                std::lock_guard lock(m_AsyncMutex);
                ++m_AsyncStats.Completed;
            }
            ++promoted;
        }
        return promoted;
    }

    void RHIPipelineCache::WaitForAsyncPipelines() {
        {
            std::unique_lock lock(m_AsyncMutex);
            m_AsyncIdleCV.wait(lock, [&] { return m_ActiveAsyncTasks.load(std::memory_order_acquire) == 0u; });
        }
        std::vector<std::future<void>> externals;
        {
            std::lock_guard lock(m_AsyncMutex);
            externals.swap(m_ExternalAsyncTasks);
        }
        for (auto& fut : externals) {
            if (fut.valid()) fut.wait();
        }
        auto& rhiDevice = RHIDevice::Get();
        if (rhiDevice.IsOwnerThread() && rhiDevice.CanCreateResources()) {
            FlushCompletedAsyncPipelines();
        }
    }

    RHIAsyncPipelineStats RHIPipelineCache::GetAsyncStats() const {
        std::lock_guard lock(m_AsyncMutex);
        RHIAsyncPipelineStats stats = m_AsyncStats;
        stats.InFlight = m_ActiveAsyncTasks.load(std::memory_order_acquire);
        return stats;
    }

    nri::Pipeline* RHIPipelineCache::FindCachedGraphicsPipeline(uint64_t hash) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources() || !m_MaxCapacity) return nullptr;

        auto it = m_Lookup.find(hash);
        if (it != m_Lookup.end() && !it->second->Lease.IsLive()) {
            m_LRUList.erase(it->second);
            m_Lookup.erase(it);
            return nullptr;
        }
        if (it != m_Lookup.end()) {
            m_HitCount++;
            m_LRUList.splice(m_LRUList.begin(), m_LRUList, it->second);
            return it->second->Pipeline;
        }
        return nullptr;
    }

    nri::Pipeline* RHIPipelineCache::GetOrCreateGraphicsPipeline(const RHIGraphicsPipelineDesc& desc) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources() || !m_MaxCapacity) return nullptr;
        if (!ValidateGraphicsPipelineDesc(rhiDevice, desc)) return nullptr;
        uint64_t hash = ComputeGraphicsPipelineHash(desc);

        // 1. Check LRU cache
        if (nri::Pipeline* cached = FindCachedGraphicsPipeline(hash)) {
            return cached;
        }

        // 2. Cache miss -> Compile on GPU
        m_MissCount++;
        auto* nativeDevice = rhiDevice.GetNRIDevice();
        const auto& nriCore = rhiDevice.GetNRICore();
        nri::Pipeline* newPipeline = CreateNativeGraphicsPipeline(
            nativeDevice, nriCore, rhiDevice.GetDriverPipelineCache(), desc, desc.Layout->GetNative(), true);
        if (!newPipeline) return nullptr;
        rhiDevice.MarkDriverPipelineCacheDirty();

        // 3. Evict least-recently-used entry if cache is full
        if (m_LRUList.size() >= m_MaxCapacity) {
            const auto& victim = m_LRUList.back();
            m_Lookup.erase(victim.Hash);
            m_LRUList.pop_back();
        }

        // 4. Insert into LRU cache
        PipelineEntry entry;
        entry.Hash = hash;
        entry.Pipeline = newPipeline;
        const auto functions = nriCore;
        entry.Lease = rhiDevice.GetResources().Publish(RHIResourceKind::Pipeline, "Pipeline", {newPipeline},
            [functions, newPipeline] { functions.DestroyPipeline(newPipeline); }, {desc.Layout->AcquireLease()});
        if (!entry.Lease.IsLive()) { nriCore.DestroyPipeline(newPipeline); return nullptr; }
        entry.IsCompute = false;
        for (const auto& shader : desc.Shaders) {
            if (!shader.SourceName.empty()) {
                entry.ShaderNames.push_back(shader.SourceName);
            }
        }

        m_LRUList.push_front(entry);
        m_Lookup[hash] = m_LRUList.begin();

        KITE_PROFILE_COUNTER("PSO.GraphicsCreated", 1);
        KITE_CORE_INFO("RHIPipelineCache: Created and cached Graphics Pipeline [Hash: 0x{0:x}] (Total cached: {1})",
            hash, m_LRUList.size());
        return newPipeline;
    }

    nri::Pipeline* RHIPipelineCache::TryGetOrCreateGraphicsPipelineAsync(const RHIGraphicsPipelineDesc& desc,
                                                                         nri::Pipeline* fallbackPipeline) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources() || !m_MaxCapacity) return fallbackPipeline;
        if (rhiDevice.IsOwnerThread()) {
            FlushCompletedAsyncPipelines();
        }
        if (!ValidateGraphicsPipelineDesc(rhiDevice, desc)) return fallbackPipeline;

        const uint64_t hash = ComputeGraphicsPipelineHash(desc);
        auto it = m_Lookup.find(hash);
        if (it != m_Lookup.end() && !it->second->Lease.IsLive()) {
            m_LRUList.erase(it->second);
            m_Lookup.erase(it);
            it = m_Lookup.end();
        }
        if (it != m_Lookup.end()) {
            m_HitCount++;
            m_LRUList.splice(m_LRUList.begin(), m_LRUList, it->second);
            {
                std::lock_guard lock(m_AsyncMutex);
                ++m_AsyncStats.CacheHits;
            }
            return it->second->Pipeline;
        }

        if (!JobSystem::IsInitialized() || JobSystem::GetTotalThreadCount() <= 1u) {
            nri::Pipeline* syncPso = GetOrCreateGraphicsPipeline(desc);
            return syncPso ? syncPso : fallbackPipeline;
        }

        {
            std::lock_guard lock(m_AsyncMutex);
            if (m_InFlightHashes.contains(hash)) {
                ++m_AsyncStats.FallbackHits;
                return fallbackPipeline;
            }
            m_InFlightHashes.insert(hash);
            ++m_AsyncStats.Submitted;
            ++m_AsyncStats.FallbackHits;
        }
        m_MissCount++;

        const uint64_t epoch = rhiDevice.GetEpoch();
        auto* nativeDevice = rhiDevice.GetNRIDevice();
        const auto nriCore = rhiDevice.GetNRICore();
        auto* driverCache = rhiDevice.GetDriverPipelineCache();
        auto* nativeLayout = desc.Layout->GetNative();
        auto layoutLease = desc.Layout->AcquireLease();
        RHIGraphicsPipelineDesc descCopy = desc;
        descCopy.Layout = nullptr;
        std::vector<std::string> shaderNames;
        for (const auto& shader : desc.Shaders) {
            if (!shader.SourceName.empty()) shaderNames.push_back(shader.SourceName);
        }

        m_ActiveAsyncTasks.fetch_add(1u, std::memory_order_acq_rel);
        auto work = [this, hash, epoch, nativeDevice, nriCore, driverCache, nativeLayout, layoutLease,
                     descCopy = std::move(descCopy), shaderNames = std::move(shaderNames)]() mutable {
            struct ActiveGuard {
                std::atomic<uint32_t>& Counter;
                std::mutex& Mutex;
                std::condition_variable& CV;
                ~ActiveGuard() {
                    std::lock_guard gLock(Mutex);
                    Counter.fetch_sub(1u, std::memory_order_acq_rel);
                    CV.notify_all();
                }
            } activeGuard{ m_ActiveAsyncTasks, m_AsyncMutex, m_AsyncIdleCV };

            nri::Pipeline* newPipeline = CreateNativeGraphicsPipeline(
                nativeDevice, nriCore, driverCache, descCopy, nativeLayout, false);
            if (newPipeline) {
                RHIDevice::Get().MarkDriverPipelineCacheDirty();
                std::lock_guard lock(m_AsyncMutex);
                m_CompletedQueue.push_back({ hash, epoch, newPipeline, std::move(layoutLease), false, std::move(shaderNames) });
            } else {
                std::lock_guard lock(m_AsyncMutex);
                m_InFlightHashes.erase(hash);
            }
        };

        bool dispatched = false;
        if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            dispatched = JobSystem::Dispatch(work).IsValid();
        }
        if (!dispatched) {
            std::lock_guard lock(m_AsyncMutex);
            std::erase_if(m_ExternalAsyncTasks, [](const std::future<void>& f) {
                return !f.valid() || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
            m_ExternalAsyncTasks.push_back(std::async(std::launch::async, std::move(work)));
        }
        return fallbackPipeline;
    }

    nri::Pipeline* RHIPipelineCache::GetOrCreateComputePipeline(const RHIComputePipelineDesc& desc) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) return nullptr;
        if (!desc.Layout || !desc.Layout->IsValid() || !desc.ComputeShader.GetData() || !desc.ComputeShader.GetSize() || !m_MaxCapacity) return nullptr;
        uint64_t hash = ComputeComputePipelineHash(desc);

        // 1. Check LRU cache
        auto it = m_Lookup.find(hash);
        if (it != m_Lookup.end() && !it->second->Lease.IsLive()) {
            m_LRUList.erase(it->second);
            m_Lookup.erase(it);
            it = m_Lookup.end();
        }
        if (it != m_Lookup.end()) {
            m_HitCount++;
            m_LRUList.splice(m_LRUList.begin(), m_LRUList, it->second);
            return it->second->Pipeline;
        }

        // 2. Cache miss -> Compile on GPU
        m_MissCount++;
        auto* nativeDevice = rhiDevice.GetNRIDevice();
        const auto& nriCore = rhiDevice.GetNRICore();
        nri::Pipeline* newPipeline = CreateNativeComputePipeline(
            nativeDevice, nriCore, rhiDevice.GetDriverPipelineCache(), desc, desc.Layout->GetNative(), true);
        if (!newPipeline) return nullptr;
        rhiDevice.MarkDriverPipelineCacheDirty();

        // 3. Evict least-recently-used entry if cache is full
        if (m_LRUList.size() >= m_MaxCapacity) {
            const auto& victim = m_LRUList.back();
            m_Lookup.erase(victim.Hash);
            m_LRUList.pop_back();
        }

        // 4. Insert into LRU cache
        PipelineEntry entry;
        entry.Hash = hash;
        entry.Pipeline = newPipeline;
        const auto functions = nriCore;
        entry.Lease = rhiDevice.GetResources().Publish(RHIResourceKind::Pipeline, "Pipeline", {newPipeline},
            [functions, newPipeline] { functions.DestroyPipeline(newPipeline); }, {desc.Layout->AcquireLease()});
        if (!entry.Lease.IsLive()) { nriCore.DestroyPipeline(newPipeline); return nullptr; }
        entry.IsCompute = true;
        if (!desc.ComputeShader.SourceName.empty()) {
            entry.ShaderNames.push_back(desc.ComputeShader.SourceName);
        }

        m_LRUList.push_front(entry);
        m_Lookup[hash] = m_LRUList.begin();

        KITE_PROFILE_COUNTER("PSO.ComputeCreated", 1);
        KITE_CORE_INFO("RHIPipelineCache: Created and cached Compute Pipeline [Hash: 0x{0:x}] (Total cached: {1})",
            hash, m_LRUList.size());
        return newPipeline;
    }

    nri::Pipeline* RHIPipelineCache::TryGetOrCreateComputePipelineAsync(const RHIComputePipelineDesc& desc,
                                                                        nri::Pipeline* fallbackPipeline) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) return fallbackPipeline;
        if (rhiDevice.IsOwnerThread()) {
            FlushCompletedAsyncPipelines();
        }
        if (!desc.Layout || !desc.Layout->IsValid() || !desc.ComputeShader.GetData() || !desc.ComputeShader.GetSize() || !m_MaxCapacity) {
            return fallbackPipeline;
        }

        const uint64_t hash = ComputeComputePipelineHash(desc);
        auto it = m_Lookup.find(hash);
        if (it != m_Lookup.end() && !it->second->Lease.IsLive()) {
            m_LRUList.erase(it->second);
            m_Lookup.erase(it);
            it = m_Lookup.end();
        }
        if (it != m_Lookup.end()) {
            m_HitCount++;
            m_LRUList.splice(m_LRUList.begin(), m_LRUList, it->second);
            {
                std::lock_guard lock(m_AsyncMutex);
                ++m_AsyncStats.CacheHits;
            }
            return it->second->Pipeline;
        }

        if (!JobSystem::IsInitialized() || JobSystem::GetTotalThreadCount() <= 1u) {
            nri::Pipeline* syncPso = GetOrCreateComputePipeline(desc);
            return syncPso ? syncPso : fallbackPipeline;
        }

        {
            std::lock_guard lock(m_AsyncMutex);
            if (m_InFlightHashes.contains(hash)) {
                ++m_AsyncStats.FallbackHits;
                return fallbackPipeline;
            }
            m_InFlightHashes.insert(hash);
            ++m_AsyncStats.Submitted;
            ++m_AsyncStats.FallbackHits;
        }
        m_MissCount++;

        const uint64_t epoch = rhiDevice.GetEpoch();
        auto* nativeDevice = rhiDevice.GetNRIDevice();
        const auto nriCore = rhiDevice.GetNRICore();
        auto* driverCache = rhiDevice.GetDriverPipelineCache();
        auto* nativeLayout = desc.Layout->GetNative();
        auto layoutLease = desc.Layout->AcquireLease();
        RHIComputePipelineDesc descCopy = desc;
        descCopy.Layout = nullptr;
        std::vector<std::string> shaderNames;
        if (!desc.ComputeShader.SourceName.empty()) shaderNames.push_back(desc.ComputeShader.SourceName);

        m_ActiveAsyncTasks.fetch_add(1u, std::memory_order_acq_rel);
        auto work = [this, hash, epoch, nativeDevice, nriCore, driverCache, nativeLayout, layoutLease,
                     descCopy = std::move(descCopy), shaderNames = std::move(shaderNames)]() mutable {
            struct ActiveGuard {
                std::atomic<uint32_t>& Counter;
                std::mutex& Mutex;
                std::condition_variable& CV;
                ~ActiveGuard() {
                    std::lock_guard gLock(Mutex);
                    Counter.fetch_sub(1u, std::memory_order_acq_rel);
                    CV.notify_all();
                }
            } activeGuard{ m_ActiveAsyncTasks, m_AsyncMutex, m_AsyncIdleCV };

            nri::Pipeline* newPipeline = CreateNativeComputePipeline(
                nativeDevice, nriCore, driverCache, descCopy, nativeLayout, false);
            if (newPipeline) {
                RHIDevice::Get().MarkDriverPipelineCacheDirty();
                std::lock_guard lock(m_AsyncMutex);
                m_CompletedQueue.push_back({ hash, epoch, newPipeline, std::move(layoutLease), true, std::move(shaderNames) });
            } else {
                std::lock_guard lock(m_AsyncMutex);
                m_InFlightHashes.erase(hash);
            }
        };

        bool dispatched = false;
        if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            dispatched = JobSystem::Dispatch(work).IsValid();
        }
        if (!dispatched) {
            std::lock_guard lock(m_AsyncMutex);
            std::erase_if(m_ExternalAsyncTasks, [](const std::future<void>& f) {
                return !f.valid() || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
            m_ExternalAsyncTasks.push_back(std::async(std::launch::async, std::move(work)));
        }
        return fallbackPipeline;
    }

}
