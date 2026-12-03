#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::RHI {

    struct CookedShaderMetadata {
        RHIShaderFormat Format = RHIShaderFormat::DXIL;
        RHIShaderStage Stage = RHIShaderStage::Vertex;
        bool Optimization = true;
        bool GenerateDebugInfo = false;
        bool EnableVulkanDXLayout = true;
        uint32_t BytecodeSize = 0;
        SHA256Digest ContentKey{};
        std::string EntryPoint = "main";
        std::string ShaderModel = "6_0";
        std::string HLSLVersion = "2021";
        std::string VulkanTargetEnv = "vulkan1.3";
        std::string SourcePath;
    };

    class CookedShaderCodec {
    public:
        static constexpr char kDomainFourCC[4] = { 'S', 'H', 'D', 'R' };
        static constexpr char kMetaFourCC[4] = { 'M', 'E', 'T', 'A' };
        static constexpr char kBytecodeFourCC[4] = { 'B', 'C', 'O', 'D' };
        static constexpr char kReflectionFourCC[4] = { 'R', 'E', 'F', 'L' };
        static constexpr uint32_t kSectionSchemaVersion = 1;

        KITE_API static bool SerializeReflection(const RHIShaderReflection& reflection,
                                        std::vector<uint8_t>& outBytes);
        KITE_API static bool DeserializeReflection(std::span<const uint8_t> bytes,
                                          RHIShaderReflection& outReflection,
                                          std::string* outError = nullptr);

        KITE_API static bool Serialize(const CookedShaderMetadata& meta,
                              std::span<const uint8_t> bytecode,
                              const RHIShaderReflection& reflection,
                              std::vector<uint8_t>& outBytes,
                              std::string* outError = nullptr);

        KITE_API static bool Deserialize(std::span<const uint8_t> bytes,
                                CookedShaderMetadata& outMeta,
                                RHIShaderBytecode& outBytecode,
                                RHIShaderReflection& outReflection,
                                std::string* outError = nullptr);
    };

    std::string NormalizeShaderTextLineEndings(std::string_view text);

} // namespace Kite::RHI
