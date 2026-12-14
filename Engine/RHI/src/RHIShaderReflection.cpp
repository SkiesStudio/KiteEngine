#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <combaseapi.h>
#include <wrl/client.h>
#endif

#ifdef GetProfileString
#undef GetProfileString
#endif
#ifdef FindResource
#undef FindResource
#endif
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <dxcapi.h>
#include <d3d12shader.h>

#include <fstream>
#include <functional>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <span>

#include "RHIShaderInternal.hpp"

namespace Kite::RHI {
    // Ensures every descriptor binding retained in a compiled SPIR-V module is
    // declared in RHIShaderReflection even when DXIL reflection dead-code strips it.
    void ReconcileSPIRVDescriptorBindings(const RHIShaderBytecode& bytecode, RHIShaderReflection& reflection) {
        if (bytecode.Format != RHIShaderFormat::SPIRV || bytecode.Data.size() < 20 || (bytecode.Data.size() % 4) != 0) {
            return;
        }
        const auto wordCountTotal = bytecode.Data.size() / 4;
        std::vector<uint32_t> words(wordCountTotal);
        std::memcpy(words.data(), bytecode.Data.data(), bytecode.Data.size());
        if (words[0] != 0x07230203u) {
            return;
        }

        struct SpirvTypeInfo {
            uint32_t Opcode = 0;
            uint32_t ElemType = 0;
            uint32_t Count = 0;
            uint32_t WidthBits = 0;
            uint32_t Dim = 0;
            uint32_t Arrayed = 0;
            uint32_t Sampled = 0;
            uint32_t ImageFormat = 0;
            uint32_t StorageClass = 0;
            std::vector<uint32_t> Members;
        };
        struct SpirvVar {
            uint32_t PtrType = 0;
            uint32_t StorageClass = 0;
        };

        std::unordered_map<uint32_t, std::string> names;
        std::unordered_map<uint32_t, uint32_t> sets, bindings, arrayStrides;
        std::unordered_set<uint32_t> bufferBlocks;
        std::unordered_set<uint32_t> nonWritable;
        std::unordered_map<uint32_t, uint32_t> uintConsts;
        std::unordered_map<uint32_t, SpirvTypeInfo> types;
        std::unordered_map<uint32_t, SpirvVar> vars;
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> memberOff;

        size_t idx = 5;
        while (idx < wordCountTotal) {
            const uint32_t opWord = words[idx];
            const uint32_t wc = opWord >> 16;
            const uint32_t op = opWord & 0xFFFFu;
            if (wc == 0 || idx + wc > wordCountTotal) break;

            if (op == 5 && wc >= 3) { // OpName
                const char* raw = reinterpret_cast<const char*>(&words[idx + 2]);
                const size_t maxBytes = (wc - 2) * 4;
                names[words[idx + 1]] = std::string(raw, strnlen(raw, maxBytes));
            } else if (op == 71 && wc >= 3) { // OpDecorate
                const uint32_t id = words[idx + 1];
                const uint32_t dec = words[idx + 2];
                if (dec == 33 && wc >= 4) bindings[id] = words[idx + 3];
                else if (dec == 34 && wc >= 4) sets[id] = words[idx + 3];
                else if (dec == 6 && wc >= 4) arrayStrides[id] = words[idx + 3];
                else if (dec == 3) bufferBlocks.insert(id);
                else if (dec == 24) nonWritable.insert(id); // DecorationNonWritable
            } else if (op == 72 && wc >= 4) { // OpMemberDecorate
                if (words[idx + 3] == 35 && wc >= 5) memberOff[{words[idx + 1], words[idx + 2]}] = words[idx + 4];
                else if (words[idx + 3] == 24) nonWritable.insert(words[idx + 1]); // Struct member NonWritable -> read-only buffer
            } else if (op == 21 && wc >= 4) { // OpTypeInt
                types[words[idx + 1]] = { op, 0, 0, words[idx + 2] };
            } else if (op == 22 && wc >= 3) { // OpTypeFloat
                types[words[idx + 1]] = { op, 0, 0, words[idx + 2] };
            } else if (op == 23 && wc >= 4) { // OpTypeVector
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 24 && wc >= 4) { // OpTypeMatrix
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 25 && wc >= 9) { // OpTypeImage
                SpirvTypeInfo info{};
                info.Opcode = op;
                info.ElemType = words[idx + 2];
                info.Dim = words[idx + 3];
                info.Arrayed = words[idx + 5];
                info.Sampled = words[idx + 7];
                info.ImageFormat = words[idx + 8]; // 40 = R64ui, 35 = R32ui, etc.
                types[words[idx + 1]] = info;
            } else if (op == 26 && wc >= 2) { // OpTypeSampler
                types[words[idx + 1]] = { op };
            } else if (op == 27 && wc >= 3) { // OpTypeSampledImage
                types[words[idx + 1]] = { op, words[idx + 2] };
            } else if (op == 28 && wc >= 4) { // OpTypeArray
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 30 && wc >= 2) { // OpTypeStruct
                SpirvTypeInfo info{}; info.Opcode = op;
                for (uint32_t m = 2; m < wc; ++m) info.Members.push_back(words[idx + m]);
                types[words[idx + 1]] = std::move(info);
            } else if (op == 32 && wc >= 4) { // OpTypePointer
                SpirvTypeInfo info{}; info.Opcode = op; info.StorageClass = words[idx + 2]; info.ElemType = words[idx + 3];
                types[words[idx + 1]] = info;
            } else if (op == 43 && wc >= 4) { // OpConstant
                uintConsts[words[idx + 2]] = words[idx + 3];
            } else if (op == 59 && wc >= 4) { // OpVariable
                vars[words[idx + 2]] = { words[idx + 1], words[idx + 3] };
            } else if (op == 5341u && wc >= 2) { // OpTypeAccelerationStructureKHR
                types[words[idx + 1]] = { op };
            }
            idx += wc;
        }

        std::function<uint32_t(uint32_t)> byteSize = [&](uint32_t typeId) -> uint32_t {
            const auto it = types.find(typeId);
            if (it == types.end()) return 0u;
            const auto& t = it->second;
            if (t.Opcode == 21 || t.Opcode == 22) return t.WidthBits / 8u;
            if (t.Opcode == 23 || t.Opcode == 24) return byteSize(t.ElemType) * t.Count;
            if (t.Opcode == 28) {
                const uint32_t len = uintConsts.contains(t.Count) ? uintConsts[t.Count] : 1u;
                const uint32_t stride = arrayStrides.contains(typeId) ? arrayStrides[typeId] : byteSize(t.ElemType);
                return stride * len;
            }
            if (t.Opcode == 30 && !t.Members.empty()) {
                const uint32_t lastIdx = static_cast<uint32_t>(t.Members.size() - 1);
                const uint32_t lastOff = memberOff.contains({typeId, lastIdx}) ? memberOff[{typeId, lastIdx}] : 0u;
                const uint32_t raw = lastOff + byteSize(t.Members.back());
                return (raw + 15u) & ~15u;
            }
            return 0u;
        };

        for (const auto& [varId, var] : vars) {
            if (!sets.contains(varId) || !bindings.contains(varId)) continue;
            if (var.StorageClass != 0u && var.StorageClass != 2u && var.StorageClass != 12u) continue;
            const uint32_t space = sets[varId];
            uint32_t slot = bindings[varId];
            const auto ptrIt = types.find(var.PtrType);
            if (ptrIt == types.end()) continue;
            uint32_t baseTypeId = ptrIt->second.ElemType;
            uint32_t bindCount = 1u;
            if (auto baseIt = types.find(baseTypeId); baseIt != types.end() && baseIt->second.Opcode == 28) {
                bindCount = uintConsts.contains(baseIt->second.Count) ? uintConsts[baseIt->second.Count] : 1u;
                baseTypeId = baseIt->second.ElemType;
            }
            const auto baseIt = types.find(baseTypeId);
            if (baseIt == types.end()) continue;
            const auto& bt = baseIt->second;

            RHIResourceType resType = RHIResourceType::Unknown;
            uint32_t texDim = 0u;
            if (var.StorageClass == 0u) { // UniformConstant
                if (bt.Opcode == 26) resType = RHIResourceType::Sampler;
                else if (bt.Opcode == 25) {
                    if (bt.Dim == 5) resType = bt.Sampled == 2 ? RHIResourceType::StorageTexture : RHIResourceType::Texture;
                    else resType = bt.Sampled == 2 ? RHIResourceType::StorageTexture : RHIResourceType::Texture;
                    texDim = (bt.Dim == 1) ? (bt.Arrayed ? kRHITextureDimension2DArray : kRHITextureDimension2D) : 0xffffffffu;
                } else if (bt.Opcode == 27) {
                    resType = RHIResourceType::Texture;
                } else if (bt.Opcode == 5341u) {
                    resType = RHIResourceType::AccelerationStructure;
                }
            } else if (var.StorageClass == 2u && !bufferBlocks.contains(baseTypeId)) {
                resType = RHIResourceType::ConstantBuffer;
            } else if (var.StorageClass == 12u || (var.StorageClass == 2u && bufferBlocks.contains(baseTypeId))) {
                const bool isReadOnly = nonWritable.contains(varId) || nonWritable.contains(baseTypeId);
                resType = isReadOnly ? RHIResourceType::StructuredBuffer : RHIResourceType::StorageBuffer;
            }
            if (resType == RHIResourceType::Unknown) continue;
            // Undo DXC -fvk-s-shift 128 applied during SPIR-V compilation so BindPoint stays in HLSL register space.
            if (resType == RHIResourceType::Sampler && slot >= 128u) {
                slot -= 128u;
            }

            std::string resName = names.contains(varId) ? names[varId] : ("SPIRV_" + std::to_string(space) + "_" + std::to_string(slot));
            const bool exists = std::any_of(reflection.Resources.begin(), reflection.Resources.end(), [&](const auto& r) {
                return (r.Space == space && r.BindPoint == slot && r.Type == resType) || r.Name == resName;
            });
            if (exists) continue;
            RHIShaderResourceBinding b;
            b.Name = resName;
            b.Type = resType;
            b.BindPoint = slot;
            b.BindCount = bindCount;
            b.Space = space;
            b.Stage = reflection.Stage;
            b.TextureDimension = texDim;
            reflection.Resources.push_back(std::move(b));

            if (resType == RHIResourceType::ConstantBuffer && !reflection.FindConstantBuffer(resName)) {
                RHIShaderConstantBuffer cb;
                cb.Name = std::move(resName);
                cb.BindPoint = slot;
                cb.Space = space;
                cb.Size = byteSize(baseTypeId);
                reflection.ConstantBuffers.push_back(std::move(cb));
            }
        }
    }

    // =========================================================================
    // Shader Reflection & Pipeline Layout Implementation
    // =========================================================================

    nri::PipelineLayoutDesc RHIAutoPipelineLayout::GetDesc() const {
        NRIDescriptorSets.clear();
        NRIDescriptorSets.reserve(DescriptorSets.size());
        for (const auto& setStorage : DescriptorSets) {
            nri::DescriptorSetDesc setDesc = {};
            setDesc.registerSpace = setStorage.RegisterSpace;
            setDesc.ranges = setStorage.Ranges.data();
            setDesc.rangeNum = static_cast<uint32_t>(setStorage.Ranges.size());
            setDesc.flags = nri::DescriptorSetBits::NONE;
            NRIDescriptorSets.push_back(setDesc);
        }

        nri::PipelineLayoutDesc desc = {};
        desc.rootRegisterSpace = RootRegisterSpace;
        desc.rootConstants = RootConstants.empty() ? nullptr : RootConstants.data();
        desc.rootConstantNum = static_cast<uint32_t>(RootConstants.size());
        desc.rootDescriptors = RootDescriptors.empty() ? nullptr : RootDescriptors.data();
        desc.rootDescriptorNum = static_cast<uint32_t>(RootDescriptors.size());
        desc.rootSamplers = RootSamplers.empty() ? nullptr : RootSamplers.data();
        desc.rootSamplerNum = static_cast<uint32_t>(RootSamplers.size());
        desc.descriptorSets = NRIDescriptorSets.empty() ? nullptr : NRIDescriptorSets.data();
        desc.descriptorSetNum = static_cast<uint32_t>(NRIDescriptorSets.size());
        desc.shaderStages = ShaderStages;
        desc.flags = Flags;
        return desc;
    }

    const RHIShaderResourceBinding* RHIShaderReflection::FindResource(const std::string& name) const {
        for (const auto& res : Resources) {
            if (res.Name == name) return &res;
        }
        return nullptr;
    }

    const RHIShaderConstantBuffer* RHIShaderReflection::FindConstantBuffer(const std::string& name) const {
        for (const auto& cb : ConstantBuffers) {
            if (cb.Name == name) return &cb;
        }
        return nullptr;
    }

    RHIAutoPipelineLayout RHIShaderReflection::BuildPipelineLayoutDesc(uint32_t rootRegisterSpace) const {
        RHIAutoPipelineLayout layout;
        // NRI 190's ALL is zero and is only a lazy barrier/visibility default.
        // Pipeline layouts must contain the concrete stages of their shaders,
        // including stages that expose no reflected resources.
        layout.ShaderStages = RHIShaderCompiler::StageToNRI(Stage) | AdditionalStages;

        auto isPushConstantName = [](const std::string& name) {
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return (lower.find("pushconstant") != std::string::npos || lower.find("rootconstant") != std::string::npos ||
                    lower.find("push_constant") != std::string::npos || lower.find("root_constant") != std::string::npos);
        };

        std::map<uint32_t, std::vector<nri::DescriptorRangeDesc>> setMap;
        uint32_t maxSpace = 0;

        for (const auto& res : Resources) {
            // Check if this resource is a Root/Push Constant
            if (res.Type == RHIResourceType::ConstantBuffer && isPushConstantName(res.Name)) {
                const auto* cb = FindConstantBuffer(res.Name);
                uint32_t size = cb ? cb->Size : 128;
                if (size == 0) size = 128;
                size = (size + 3) & ~3; // multiple of 4

                bool found = false;
                for (auto& existingRc : layout.RootConstants) {
                    if (existingRc.registerIndex == res.BindPoint) {
                        existingRc.shaderStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                        existingRc.size = std::max(existingRc.size, size);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    nri::RootConstantDesc rc = {};
                    rc.registerIndex = res.BindPoint;
                    rc.size = size;
                    rc.shaderStages = RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                    layout.RootConstants.push_back(rc);
                }
                continue;
            }

            if (res.Space > maxSpace) {
                maxSpace = res.Space;
            }

            // Map resource type to NRI DescriptorType
            nri::DescriptorType nriType = nri::DescriptorType::CONSTANT_BUFFER;
            switch (res.Type) {
                case RHIResourceType::ConstantBuffer:
                    nriType = nri::DescriptorType::CONSTANT_BUFFER;
                    break;
                case RHIResourceType::Texture:
                    nriType = nri::DescriptorType::TEXTURE;
                    break;
                case RHIResourceType::Sampler:
                    nriType = nri::DescriptorType::SAMPLER;
                    break;
                case RHIResourceType::StorageTexture:
                    nriType = nri::DescriptorType::STORAGE_TEXTURE;
                    break;
                case RHIResourceType::StructuredBuffer:
                    nriType = nri::DescriptorType::STRUCTURED_BUFFER;
                    break;
                case RHIResourceType::StorageBuffer:
                    nriType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
                    break;
                case RHIResourceType::AccelerationStructure:
                    nriType = nri::DescriptorType::ACCELERATION_STRUCTURE;
                    break;
                default:
                    nriType = nri::DescriptorType::CONSTANT_BUFFER;
                    break;
            }

            auto& ranges = setMap[res.Space];
            bool mergedRange = false;
            for (auto& existingRange : ranges) {
                if (existingRange.baseRegisterIndex == res.BindPoint && existingRange.descriptorType == nriType) {
                    existingRange.shaderStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                    existingRange.descriptorNum = std::max(existingRange.descriptorNum, res.BindCount);
                    mergedRange = true;
                    break;
                }
            }

            if (!mergedRange) {
                nri::DescriptorRangeDesc range = {};
                range.baseRegisterIndex = res.BindPoint;
                range.descriptorNum = res.BindCount;
                range.descriptorType = nriType;
                range.shaderStages = RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                range.flags = nri::DescriptorRangeBits::NONE;
                ranges.push_back(range);
            }
        }

        // NRI requires rootRegisterSpace to avoid collisions with descriptor set spaces
        if (rootRegisterSpace == 0 && !layout.RootConstants.empty() && setMap.find(0) != setMap.end()) {
            layout.RootRegisterSpace = maxSpace + 1;
        } else {
            layout.RootRegisterSpace = rootRegisterSpace;
        }

        for (auto& [space, ranges] : setMap) {
            RHIAutoPipelineLayout::DescriptorSetStorage setStorage;
            setStorage.RegisterSpace = space;
            setStorage.Ranges = std::move(ranges);
            layout.DescriptorSets.push_back(std::move(setStorage));
        }

        return layout;
    }

    RHIShaderReflection RHIShaderReflection::Merge(const std::vector<RHIShaderReflection>& reflections) {
        RHIShaderReflection merged;
        if (reflections.empty()) return merged;

        merged.Format = reflections.front().Format;
        merged.Stage = reflections.front().Stage;
        merged.EntryPoint = reflections.front().EntryPoint;

        for (const auto& refl : reflections) {
            merged.AdditionalStages |= RHIShaderCompiler::StageToNRI(refl.Stage) | refl.AdditionalStages;
            // Merge Resources
            for (const auto& res : refl.Resources) {
                bool found = false;
                for (auto& existing : merged.Resources) {
                    if (existing.Name == res.Name && existing.Space == res.Space && existing.BindPoint == res.BindPoint) {
                        existing.AdditionalStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    merged.Resources.push_back(res);
                }
            }

            // Merge Constant Buffers
            for (const auto& cb : refl.ConstantBuffers) {
                bool found = false;
                for (auto& existingCb : merged.ConstantBuffers) {
                    if (existingCb.Name == cb.Name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    merged.ConstantBuffers.push_back(cb);
                }
            }

            // Merge Vertex Inputs (from Vertex Shader)
            if (refl.Stage == RHIShaderStage::Vertex && !refl.VertexInputs.empty()) {
                merged.VertexInputs = refl.VertexInputs;
            }

            // Thread group dimensions for graphics stages are stage-specific.
            if (refl.Stage == RHIShaderStage::Compute) {
                merged.ThreadGroupSizeX = refl.ThreadGroupSizeX;
                merged.ThreadGroupSizeY = refl.ThreadGroupSizeY;
                merged.ThreadGroupSizeZ = refl.ThreadGroupSizeZ;
            }
        }

        return merged;
    }

    RHIShaderReflection RHIShaderCompiler::ReflectWithUtils(
        void* dxcUtils,
        const void* reflectionData,
        size_t reflectionSize,
        RHIShaderStage stage,
        RHIShaderFormat format,
        const std::string& entryPoint) const
    {
        RHIShaderReflection reflection;
        reflection.Stage = stage;
        reflection.Format = format;
        reflection.EntryPoint = entryPoint;

        auto* pUtils = static_cast<IDxcUtils*>(dxcUtils);
        if (!pUtils || !reflectionData || reflectionSize == 0) return reflection;

        DxcBuffer buffer = {};
        buffer.Ptr = reflectionData;
        buffer.Size = reflectionSize;
        buffer.Encoding = 0;

        static const GUID IID_ID3D12ShaderReflection_Val = {
            0x5A58797D, 0xA72C, 0x478D, { 0x8B, 0xA2, 0xEF, 0xC6, 0xB0, 0xEF, 0xE8, 0x8E }
        };
        static const GUID IID_ID3D12LibraryReflection_Val = {
            0x8E349D19, 0x54DB, 0x4A56, { 0x9D, 0xC9, 0x11, 0x9D, 0x87, 0xBD, 0xB8, 0x04 }
        };

        auto appendBoundResource = [&](const D3D12_SHADER_INPUT_BIND_DESC& bindDesc) {
            RHIShaderResourceBinding binding;
            binding.Name = bindDesc.Name ? bindDesc.Name : "";
            binding.BindPoint = bindDesc.BindPoint;
            binding.BindCount = bindDesc.BindCount;
            binding.Space = bindDesc.Space;
            binding.Stage = stage;
            if (bindDesc.Type == D3D_SIT_TEXTURE) {
                if (bindDesc.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) {
                    binding.TextureDimension = kRHITextureDimension2D;
                } else if (bindDesc.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY) {
                    binding.TextureDimension = kRHITextureDimension2DArray;
                } else {
                    binding.TextureDimension = 0xffffffffu;
                }
            }

            switch (bindDesc.Type) {
                case D3D_SIT_CBUFFER:
                case D3D_SIT_TBUFFER:
                    binding.Type = RHIResourceType::ConstantBuffer;
                    break;
                case D3D_SIT_TEXTURE:
                    binding.Type = RHIResourceType::Texture;
                    break;
                case D3D_SIT_SAMPLER:
                    binding.Type = RHIResourceType::Sampler;
                    break;
                case D3D_SIT_UAV_RWTYPED:
                    binding.Type = RHIResourceType::StorageTexture;
                    break;
                case D3D_SIT_STRUCTURED:
                case D3D_SIT_BYTEADDRESS:
                    binding.Type = RHIResourceType::StructuredBuffer;
                    break;
                case D3D_SIT_UAV_RWSTRUCTURED:
                case D3D_SIT_UAV_RWBYTEADDRESS:
                case D3D_SIT_UAV_APPEND_STRUCTURED:
                case D3D_SIT_UAV_CONSUME_STRUCTURED:
                case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
                    binding.Type = RHIResourceType::StorageBuffer;
                    break;
                case D3D_SIT_RTACCELERATIONSTRUCTURE:
                    binding.Type = RHIResourceType::AccelerationStructure;
                    break;
                default:
                    binding.Type = RHIResourceType::Unknown;
                    break;
            }

            const bool duplicate = std::any_of(reflection.Resources.begin(), reflection.Resources.end(), [&](const auto& existing) {
                return existing.Space == binding.Space &&
                       existing.BindPoint == binding.BindPoint &&
                       existing.Type == binding.Type &&
                       existing.Name == binding.Name;
            });
            if (!duplicate) {
                reflection.Resources.push_back(std::move(binding));
            }
        };

        auto appendConstantBuffer = [&](ID3D12ShaderReflectionConstantBuffer* pCb) {
            if (!pCb) return;
            D3D12_SHADER_BUFFER_DESC cbDesc = {};
            if (FAILED(pCb->GetDesc(&cbDesc))) return;
            if (cbDesc.Type != D3D_CT_CBUFFER && cbDesc.Type != D3D_CT_TBUFFER) return;

            const std::string cbName = cbDesc.Name ? cbDesc.Name : "";
            if (reflection.FindConstantBuffer(cbName)) return;

            RHIShaderConstantBuffer cb;
            cb.Name = cbName;
            cb.Size = cbDesc.Size;

            // Match with bound resources to extract bind point & space
            for (const auto& res : reflection.Resources) {
                if (res.Type == RHIResourceType::ConstantBuffer && res.Name == cb.Name) {
                    cb.BindPoint = res.BindPoint;
                    cb.Space = res.Space;
                    break;
                }
            }

            for (UINT v = 0; v < cbDesc.Variables; ++v) {
                ID3D12ShaderReflectionVariable* pVar = pCb->GetVariableByIndex(v);
                if (!pVar) continue;

                D3D12_SHADER_VARIABLE_DESC varDesc = {};
                if (FAILED(pVar->GetDesc(&varDesc))) continue;

                RHIShaderVariable var;
                var.Name = varDesc.Name ? varDesc.Name : "";
                var.Offset = varDesc.StartOffset;
                var.Size = varDesc.Size;
                D3D12_SHADER_TYPE_DESC type{};
                if (auto* reflectedType = pVar->GetType(); reflectedType && SUCCEEDED(reflectedType->GetDesc(&type))) {
                    switch (type.Type) {
                        case D3D_SVT_FLOAT: var.ScalarType = RHIShaderScalarType::Float; break;
                        case D3D_SVT_INT:   var.ScalarType = RHIShaderScalarType::Int; break;
                        case D3D_SVT_UINT:  var.ScalarType = RHIShaderScalarType::UInt; break;
                        case D3D_SVT_BOOL:  var.ScalarType = RHIShaderScalarType::Bool; break;
                        default: break;
                    }
                    var.Rows = type.Rows;
                    var.Columns = type.Columns;
                    var.Elements = type.Elements;
                    var.RowMajor = type.Class == D3D_SVC_MATRIX_ROWS;
                    if (type.Class == D3D_SVC_STRUCT) var.ScalarType = RHIShaderScalarType::Unknown;
                }
                cb.Variables.push_back(std::move(var));
            }

            reflection.ConstantBuffers.push_back(std::move(cb));
        };

        ID3D12ShaderReflection* pShaderReflection = nullptr;
        HRESULT hr = pUtils->CreateReflection(&buffer, IID_ID3D12ShaderReflection_Val, reinterpret_cast<void**>(&pShaderReflection));
        if (FAILED(hr) || !pShaderReflection) {
            ID3D12LibraryReflection* pLibReflection = nullptr;
            const HRESULT libHr = pUtils->CreateReflection(&buffer, IID_ID3D12LibraryReflection_Val, reinterpret_cast<void**>(&pLibReflection));
            if (FAILED(libHr) || !pLibReflection) {
                KITE_CORE_WARN("RHIShaderCompiler::Reflect: CreateReflection failed with HRESULT 0x{0:x}", static_cast<uint32_t>(hr));
                return reflection;
            }
            D3D12_LIBRARY_DESC libDesc = {};
            if (SUCCEEDED(pLibReflection->GetDesc(&libDesc))) {
                for (UINT f = 0; f < libDesc.FunctionCount; ++f) {
                    ID3D12FunctionReflection* pFn = pLibReflection->GetFunctionByIndex(static_cast<INT>(f));
                    if (!pFn) continue;
                    D3D12_FUNCTION_DESC fnDesc = {};
                    if (FAILED(pFn->GetDesc(&fnDesc))) continue;
                    for (UINT i = 0; i < fnDesc.BoundResources; ++i) {
                        D3D12_SHADER_INPUT_BIND_DESC bindDesc = {};
                        if (SUCCEEDED(pFn->GetResourceBindingDesc(i, &bindDesc))) {
                            appendBoundResource(bindDesc);
                        }
                    }
                    for (UINT i = 0; i < fnDesc.ConstantBuffers; ++i) {
                        appendConstantBuffer(pFn->GetConstantBufferByIndex(i));
                    }
                }
            }
            pLibReflection->Release();
            return reflection;
        }

        D3D12_SHADER_DESC shaderDesc = {};
        if (SUCCEEDED(pShaderReflection->GetDesc(&shaderDesc))) {
            // 1. Thread group size (for compute, amplification and mesh shaders)
            pShaderReflection->GetThreadGroupSize(
                &reflection.ThreadGroupSizeX,
                &reflection.ThreadGroupSizeY,
                &reflection.ThreadGroupSizeZ
            );

            // 2. Bound resources (SRV, UAV, CBV, Sampler, AccelerationStructure)
            for (UINT i = 0; i < shaderDesc.BoundResources; ++i) {
                D3D12_SHADER_INPUT_BIND_DESC bindDesc = {};
                if (SUCCEEDED(pShaderReflection->GetResourceBindingDesc(i, &bindDesc))) {
                    appendBoundResource(bindDesc);
                }
            }

            // 3. Constant buffers and their variables
            for (UINT i = 0; i < shaderDesc.ConstantBuffers; ++i) {
                appendConstantBuffer(pShaderReflection->GetConstantBufferByIndex(i));
            }

            // 4. Vertex inputs (Input Parameters)
            for (UINT i = 0; i < shaderDesc.InputParameters; ++i) {
                D3D12_SIGNATURE_PARAMETER_DESC paramDesc = {};
                if (FAILED(pShaderReflection->GetInputParameterDesc(i, &paramDesc))) continue;
                if (paramDesc.SystemValueType != D3D_NAME_UNDEFINED ||
                    (paramDesc.SemanticName &&
                     (paramDesc.SemanticName[0] == 'S' || paramDesc.SemanticName[0] == 's') &&
                     (paramDesc.SemanticName[1] == 'V' || paramDesc.SemanticName[1] == 'v') &&
                     paramDesc.SemanticName[2] == '_')) {
                    continue;
                }

                RHIVertexAttribute attr;
                attr.SemanticName = paramDesc.SemanticName ? paramDesc.SemanticName : "";
                attr.SemanticIndex = paramDesc.SemanticIndex;
                attr.Register = paramDesc.Register;

                uint32_t count = 0;
                BYTE mask = paramDesc.Mask;
                while (mask > 0) {
                    if (mask & 1) count++;
                    mask >>= 1;
                }
                attr.ComponentCount = count > 0 ? count : 4;

                reflection.VertexInputs.push_back(std::move(attr));
            }
        }

        pShaderReflection->Release();
        return reflection;
    }

    RHIShaderReflection RHIShaderCompiler::Reflect(
        const void* reflectionData,
        size_t reflectionSize,
        RHIShaderStage stage,
        RHIShaderFormat format,
        const std::string& entryPoint)
    {
        if (!IsInitialized() && !Init()) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        if (!reflectionData || reflectionSize == 0) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Utils) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        return ReflectWithUtils(worker.Utils, reflectionData, reflectionSize, stage, format, entryPoint);
    }

    RHIShaderReflection RHIShaderCompiler::Reflect(const RHIShaderBytecode& bytecode) {
        if (!bytecode.IsValid()) return RHIShaderReflection{};
        return Reflect(bytecode.GetData(), bytecode.GetSize(), bytecode.Stage, bytecode.Format, bytecode.EntryPoint);
    }

    RHIShaderReflection RHIShaderCompiler::ReflectFromSourceWithWorker(const DxcWorkerContext& worker, const RHIShaderCompileDesc& desc) const {
        auto* pCompiler = static_cast<IDxcCompiler3*>(worker.Compiler);
        Microsoft::WRL::ComPtr<VfsDxcIncludeHandler> vfsIncludeHandler(
            new VfsDxcIncludeHandler(static_cast<IDxcUtils*>(worker.Utils),
                                     static_cast<IDxcIncludeHandler*>(worker.IncludeHandler),
                                     desc.SourcePath,
                                     desc.IncludeDirs));
        auto* pIncludeHandler = vfsIncludeHandler.Get();
        if (!pCompiler) return RHIShaderReflection{};

        DxcBuffer sourceBuffer = {};
        sourceBuffer.Ptr = desc.Source.data();
        sourceBuffer.Size = desc.Source.size();
        sourceBuffer.Encoding = DXC_CP_UTF8;

        std::vector<std::wstring> wargs;
        const bool isRayTracingLibrary =
            desc.Stage == RHIShaderStage::RayGen ||
            desc.Stage == RHIShaderStage::Miss ||
            desc.Stage == RHIShaderStage::ClosestHit ||
            desc.Stage == RHIShaderStage::AnyHit ||
            desc.Stage == RHIShaderStage::Intersection ||
            desc.Stage == RHIShaderStage::Callable;
        if (!isRayTracingLibrary && !desc.EntryPoint.empty()) {
            wargs.push_back(L"-E");
            wargs.push_back(ToWide(desc.EntryPoint));
        }
        wargs.push_back(L"-T");
        wargs.push_back(ToWide(GetProfileTarget(desc.Stage, desc.ShaderModel)));
        if (!desc.HLSLVersion.empty()) {
            wargs.push_back(L"-HV");
            wargs.push_back(ToWide(desc.HLSLVersion));
        }
        wargs.push_back(L"-O0");
        wargs.push_back(L"-Zpc");
        wargs.push_back(L"-D");
        wargs.push_back(L"__directx__=1");
        wargs.push_back(L"-D");
        wargs.push_back(L"_DX12=1");

        for (const auto& macro : desc.Macros) {
            std::wstring def = ToWide(macro.Name);
            if (!macro.Definition.empty()) {
                def += L"=" + ToWide(macro.Definition);
            }
            wargs.push_back(L"-D");
            wargs.push_back(def);
        }
        for (const auto& incDir : desc.IncludeDirs) {
            wargs.push_back(L"-I");
            wargs.push_back(ToWide(incDir));
        }
        if (!desc.SourcePath.empty()) {
            auto p = PathFromUtf8(desc.SourcePath);
            if (p.has_parent_path()) {
                wargs.push_back(L"-I");
                wargs.push_back(ToWide(PathToUtf8(p.parent_path())));
            }
        }

        std::vector<LPCWSTR> pszArgs;
        pszArgs.reserve(wargs.size());
        for (const auto& w : wargs) {
            pszArgs.push_back(w.c_str());
        }

        IDxcResult* pCompileResult = nullptr;
        HRESULT hr = pCompiler->Compile(
            &sourceBuffer,
            pszArgs.data(),
            static_cast<UINT32>(pszArgs.size()),
            pIncludeHandler,
            IID_PPV_ARGS(&pCompileResult)
        );

        RHIShaderReflection reflection;
        reflection.Stage = desc.Stage;
        reflection.Format = desc.Format;
        reflection.EntryPoint = desc.EntryPoint;

        if (SUCCEEDED(hr) && pCompileResult) {
            IDxcBlob* pReflBlob = nullptr;
            if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_REFLECTION, IID_PPV_ARGS(&pReflBlob), nullptr)) && pReflBlob) {
                reflection = ReflectWithUtils(worker.Utils, pReflBlob->GetBufferPointer(), pReflBlob->GetBufferSize(), desc.Stage, desc.Format, desc.EntryPoint);
                pReflBlob->Release();
            } else {
                IDxcBlob* pObjBlob = nullptr;
                if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&pObjBlob), nullptr)) && pObjBlob) {
                    reflection = ReflectWithUtils(worker.Utils, pObjBlob->GetBufferPointer(), pObjBlob->GetBufferSize(), desc.Stage, desc.Format, desc.EntryPoint);
                    pObjBlob->Release();
                }
            }
            pCompileResult->Release();
        }

        return reflection;
    }

    RHIShaderReflection RHIShaderCompiler::ReflectFromSource(const RHIShaderCompileDesc& desc) {
        if (!IsInitialized() && !Init()) return RHIShaderReflection{};
        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Compiler || !worker.Utils) {
            return RHIShaderReflection{};
        }
        return ReflectFromSourceWithWorker(worker, desc);
    }

    RHIShaderBytecodeStats RHIShaderCompiler::InspectBytecodeStats(const RHIShaderBytecode& bytecode) {
        RHIShaderBytecodeStats stats{};
        stats.Format = bytecode.Format;
        stats.Stage = bytecode.Stage;
        stats.BytecodeBytes = bytecode.GetSize();
        if (!bytecode.IsValid()) {
            return stats;
        }

        if (bytecode.Format == RHIShaderFormat::SPIRV) {
            if (bytecode.Data.size() < 20u || (bytecode.Data.size() % 4u) != 0u) {
                return stats;
            }
            const size_t wordCount = bytecode.Data.size() / 4u;
            std::vector<uint32_t> words(wordCount);
            std::memcpy(words.data(), bytecode.Data.data(), bytecode.Data.size());
            if (words[0] != 0x07230203u) {
                return stats;
            }

            std::unordered_set<uint32_t> builtInIds;
            uint32_t nonBuiltInInputVars = 0u;
            uint32_t irOpCount = 0u;
            uint32_t texOpCount = 0u;
            bool insideFunction = false;

            size_t idx = 5u;
            while (idx < wordCount) {
                const uint32_t opWord = words[idx];
                const uint32_t wc = opWord >> 16u;
                const uint32_t op = opWord & 0xFFFFu;
                if (wc == 0u || idx + wc > wordCount) break;

                if (op == 71u && wc >= 3u) { // OpDecorate
                    if (words[idx + 2u] == 11u) { // DecorationBuiltIn
                        builtInIds.insert(words[idx + 1u]);
                    }
                } else if (op == 59u && wc >= 4u) { // OpVariable
                    const uint32_t varId = words[idx + 2u];
                    const uint32_t storageClass = words[idx + 3u];
                    if (storageClass == 1u && !builtInIds.contains(varId)) { // StorageClassInput
                        ++nonBuiltInInputVars;
                    }
                } else if (op == 54u) { // OpFunction
                    insideFunction = true;
                } else if (op == 56u) { // OpFunctionEnd
                    insideFunction = false;
                } else if (insideFunction && op != 55u && op != 248u && op != 249u) {
                    // Count executable function body IR operations (excluding OpLabel/OpFunctionParameter metadata headers)
                    ++irOpCount;
                    // SPIR-V image sample/fetch/read/gather opcodes: 87..98, 105..107
                    if ((op >= 87u && op <= 98u) || (op >= 105u && op <= 107u)) {
                        ++texOpCount;
                    }
                }
                idx += wc;
            }

            stats.InstructionStatsAvailable = true;
            stats.InstructionCounterKind = "SPIR-V IR ops";
            stats.InstructionCount = irOpCount;
            stats.TextureSampleInstructions = texOpCount;
            stats.TempRegisterCountAvailable = false;
            stats.TempRegisterCount = 0u;
            stats.InputParameterCountAvailable = true;
            stats.InputParameterCount = nonBuiltInInputVars;
            return stats;
        }

        if (bytecode.Format == RHIShaderFormat::DXIL) {
            auto& compiler = RHIShaderCompiler::Get();
            if (!compiler.IsInitialized() && !compiler.Init()) {
                return stats;
            }
            ScopedDxcWorker workerScope(compiler);
            DxcWorkerContext worker{};
            if (!workerScope.Acquire(worker) || !worker.Utils) {
                return stats;
            }
            auto* pUtils = static_cast<IDxcUtils*>(worker.Utils);
            DxcBuffer buffer{};
            buffer.Ptr = bytecode.GetData();
            buffer.Size = bytecode.GetSize();
            buffer.Encoding = 0u;

            static const GUID IID_ID3D12ShaderReflection_Val = {
                0x5A58797D, 0xA72C, 0x478D, { 0x8B, 0xA2, 0xEF, 0xC6, 0xB0, 0xEF, 0xE8, 0x8E }
            };
            ID3D12ShaderReflection* pRefl = nullptr;
            if (FAILED(pUtils->CreateReflection(&buffer, IID_ID3D12ShaderReflection_Val, reinterpret_cast<void**>(&pRefl))) || !pRefl) {
                return stats;
            }

            D3D12_SHADER_DESC sd{};
            if (SUCCEEDED(pRefl->GetDesc(&sd))) {
                stats.InstructionStatsAvailable = true;
                stats.InstructionCounterKind = "DXIL";
                stats.InstructionCount = sd.InstructionCount;
                stats.TextureSampleInstructions =
                    sd.TextureNormalInstructions +
                    sd.TextureLoadInstructions +
                    sd.TextureCompInstructions +
                    sd.TextureBiasInstructions +
                    sd.TextureGradientInstructions;
                stats.TempRegisterCountAvailable = true;
                stats.TempRegisterCount = sd.TempRegisterCount;

                uint32_t nonSystemInputs = 0u;
                for (UINT i = 0u; i < sd.InputParameters; ++i) {
                    D3D12_SIGNATURE_PARAMETER_DESC pd{};
                    if (FAILED(pRefl->GetInputParameterDesc(i, &pd))) continue;
                    const bool isSV = (pd.SystemValueType != D3D_NAME_UNDEFINED) ||
                        (pd.SemanticName &&
                         (pd.SemanticName[0] == 'S' || pd.SemanticName[0] == 's') &&
                         (pd.SemanticName[1] == 'V' || pd.SemanticName[1] == 'v') &&
                         pd.SemanticName[2] == '_');
                    if (!isSV) {
                        ++nonSystemInputs;
                    }
                }
                stats.InputParameterCountAvailable = true;
                stats.InputParameterCount = nonSystemInputs;
            }
            pRefl->Release();
        }

        return stats;
    }

}

