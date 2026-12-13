#pragma once
#include <Kite/Export.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <NRI.h>

#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <functional>

namespace Kite::RHI {

    enum class RHIShaderStage : uint8_t {
        Vertex,
        Fragment, // alias Pixel
        Compute,
        Geometry,
        Hull,     // Tessellation Control
        Domain,   // Tessellation Evaluation
        Task,     // Amplification
        Mesh,
        RayGen,
        Miss,
        ClosestHit,
        AnyHit,
        Intersection,
        Callable
    };

    enum class RHIShaderFormat : uint8_t {
        DXIL,   // Direct3D 12 standard bytecode (SM 6.0+)
        SPIRV,  // Vulkan 1.3 standard bytecode
        DXBC    // Legacy D3D11 / fallback bytecode (SM 5.0)
    };

    struct RHIShaderMacro {
        std::string Name;
        std::string Definition;
    };

    struct RHIShaderCompileDesc {
        std::string Source;                          // HLSL source code string
        std::string SourcePath;                      // Optional file path (for debug info & relative includes)
        std::string EntryPoint = "main";             // Entry point function name
        RHIShaderStage Stage = RHIShaderStage::Vertex;
        RHIShaderFormat Format = RHIShaderFormat::DXIL;
        std::string ShaderModel = "6_0";             // "6_0", "6_2", "6_5", "6_6"
        std::string HLSLVersion = "2021";            // "2016", "2017", "2018", "2021"
        std::vector<RHIShaderMacro> Macros;          // Preprocessor macro definitions
        std::vector<std::string> IncludeDirs;        // Additional include directories
        bool Optimization = true;                    // Enable -O3 optimization
        bool GenerateDebugInfo = false;              // Embed debug symbols
        bool EnableVulkanDXLayout = true;            // -fvk-use-dx-layout for SPIR-V
        std::string VulkanTargetEnv = "vulkan1.3";   // -fspv-target-env=vulkan1.3
    };

    struct RHIShaderBytecode {
        std::vector<uint8_t> Data;
        RHIShaderFormat Format = RHIShaderFormat::DXIL;
        RHIShaderStage Stage = RHIShaderStage::Vertex;
        std::string EntryPoint = "main";
        std::string SourceName;
        mutable uint64_t CachedBytecodeHash = 0;
        mutable size_t CachedBytecodeSize = 0;
        mutable uint64_t CachedBytecodeHead = 0;
        mutable uint64_t CachedBytecodeTail = 0;

        bool IsValid() const { return !Data.empty(); }
        size_t GetSize() const { return Data.size(); }
        const uint8_t* GetData() const { return Data.data(); }

        uint64_t GetBytecodeHash() const {
            if (Data.empty()) {
                return 0xcbf29ce484222325ULL;
            }
            uint64_t head = 0;
            uint64_t tail = 0;
            const size_t n = Data.size();
            const size_t headCopy = n < sizeof(uint64_t) ? n : sizeof(uint64_t);
            std::memcpy(&head, Data.data(), headCopy);
            std::memcpy(&tail, Data.data() + (n - headCopy), headCopy);
            if (CachedBytecodeHash != 0 &&
                CachedBytecodeSize == n &&
                CachedBytecodeHead == head &&
                CachedBytecodeTail == tail) {
                return CachedBytecodeHash;
            }
            uint64_t hash = 0xcbf29ce484222325ULL;
            for (size_t i = 0; i < n; ++i) {
                hash ^= static_cast<uint64_t>(Data[i]);
                hash *= 0x100000001b3ULL;
            }
            if (hash == 0) {
                hash = 1ULL;
            }
            CachedBytecodeHash = hash;
            CachedBytecodeSize = n;
            CachedBytecodeHead = head;
            CachedBytecodeTail = tail;
            return hash;
        }

        // Convert to NRI ShaderDesc descriptor ready for pipeline creation
        nri::ShaderDesc ToNRIShaderDesc() const;

        // Persist bytecode to disk
        bool SaveToFile(const std::filesystem::path& filepath) const;

        // Load precompiled bytecode from disk
        static RHIShaderBytecode LoadFromFile(const std::filesystem::path& filepath,
                                              RHIShaderFormat format,
                                              RHIShaderStage stage,
                                              const std::string& entryPoint = "main");
    };

    enum class RHIResourceType : uint8_t {
        ConstantBuffer,        // CBV / cbuffer (b#)
        Texture,               // SRV / Texture2D, TextureCube (t#)
        Sampler,               // Sampler / SamplerState (s#)
        StorageTexture,        // UAV / RWTexture2D (u#)
        StructuredBuffer,      // SRV / StructuredBuffer (t#)
        StorageBuffer,         // UAV / RWStructuredBuffer (u#)
        AccelerationStructure, // Ray tracing TLAS (t#)
        Unknown
    };

    enum class RHIShaderScalarType : uint8_t { Unknown, Float, Int, UInt, Bool };

    struct RHIShaderVariable {
        std::string Name;
        uint32_t Offset = 0;
        uint32_t Size = 0;
        RHIShaderScalarType ScalarType = RHIShaderScalarType::Unknown;
        uint32_t Rows = 1;
        uint32_t Columns = 1;
        uint32_t Elements = 0;
        bool RowMajor = false;

        bool operator==(const RHIShaderVariable&) const = default;
    };

    struct RHIShaderConstantBuffer {
        std::string Name;
        uint32_t BindPoint = 0;
        uint32_t Space = 0;
        uint32_t Size = 0;
        std::vector<RHIShaderVariable> Variables;

        bool operator==(const RHIShaderConstantBuffer&) const = default;
    };

    inline constexpr uint32_t kRHITextureDimension2D = 2u;
    inline constexpr uint32_t kRHITextureDimension2DArray = 20u;

    struct RHIShaderResourceBinding {
        std::string Name;
        RHIResourceType Type = RHIResourceType::Unknown;
        uint32_t BindPoint = 0;
        uint32_t BindCount = 1;
        uint32_t Space = 0;
        RHIShaderStage Stage = RHIShaderStage::Vertex;
        // Zero means unspecified (legacy/synthetic metadata); 2 means Texture2D; 20 means Texture2DArray.
        uint32_t TextureDimension = 0;
        nri::StageBits AdditionalStages{}; // Concrete merged stages; zero means single Stage above.

        bool operator==(const RHIShaderResourceBinding&) const = default;
    };

    struct RHIVertexAttribute {
        std::string SemanticName;
        uint32_t SemanticIndex = 0;
        uint32_t Register = 0;
        uint32_t ComponentCount = 4;

        bool operator==(const RHIVertexAttribute&) const = default;
    };

    struct RHIShaderBytecodeStats {
        RHIShaderFormat Format = RHIShaderFormat::DXIL;
        RHIShaderStage Stage = RHIShaderStage::Fragment;
        size_t BytecodeBytes = 0;
        bool InstructionStatsAvailable = false;
        std::string InstructionCounterKind; // "DXIL" or "SPIR-V IR ops"
        uint32_t InstructionCount = 0;
        uint32_t TextureSampleInstructions = 0;
        bool TempRegisterCountAvailable = false;
        uint32_t TempRegisterCount = 0;
        bool InputParameterCountAvailable = false;
        uint32_t InputParameterCount = 0;
    };

    struct RHIAutoPipelineLayout {
        std::vector<nri::RootConstantDesc> RootConstants;
        std::vector<nri::RootDescriptorDesc> RootDescriptors;
        std::vector<nri::RootSamplerDesc> RootSamplers;

        struct DescriptorSetStorage {
            uint32_t RegisterSpace = 0;
            std::vector<nri::DescriptorRangeDesc> Ranges;
        };
        std::vector<DescriptorSetStorage> DescriptorSets;

        mutable std::vector<nri::DescriptorSetDesc> NRIDescriptorSets;
        nri::StageBits ShaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        nri::PipelineLayoutBits Flags = nri::PipelineLayoutBits::NONE;
        uint32_t RootRegisterSpace = 0;

        nri::PipelineLayoutDesc GetDesc() const;
    };

    struct RHIShaderReflection {
        RHIShaderStage Stage = RHIShaderStage::Vertex;
        nri::StageBits AdditionalStages{};
        RHIShaderFormat Format = RHIShaderFormat::DXIL;
        std::string EntryPoint = "main";

        std::vector<RHIShaderResourceBinding> Resources;
        std::vector<RHIShaderConstantBuffer> ConstantBuffers;
        std::vector<RHIVertexAttribute> VertexInputs;

        uint32_t ThreadGroupSizeX = 1;
        uint32_t ThreadGroupSizeY = 1;
        uint32_t ThreadGroupSizeZ = 1;

        bool operator==(const RHIShaderReflection&) const = default;

#ifdef FindResource
#undef FindResource
#endif

        KITE_API const RHIShaderResourceBinding* FindResource(const std::string& name) const;
        KITE_API const RHIShaderConstantBuffer* FindConstantBuffer(const std::string& name) const;

        const RHIShaderResourceBinding* GetResource(const std::string& name) const { return FindResource(name); }
        const RHIShaderConstantBuffer* GetConstantBuffer(const std::string& name) const { return FindConstantBuffer(name); }

        // Build unified NRI PipelineLayoutDesc layout data (Root Signatures for D3D12 & Descriptor Set Layouts for Vulkan)
        KITE_API RHIAutoPipelineLayout BuildPipelineLayoutDesc(uint32_t rootRegisterSpace = 0) const;

        // Merge multiple shader reflections (e.g. VS + PS) into a unified cross-stage reflection
        KITE_API static RHIShaderReflection Merge(const std::vector<RHIShaderReflection>& reflections);
    };

    struct RHIShaderCompileResult {
        bool Success = false;
        RHIShaderBytecode Bytecode;
        std::string ErrorMessage;
        std::string WarningMessage;
        bool IsCacheHit = false;             // True if loaded directly from valid bytecode cache
        std::filesystem::path CachedPath;    // Filepath to the cached .dxil or .spv bytecode
        RHIShaderReflection Reflection;      // Extracted shader reflection metadata
    };

    class RHIShaderCompiler {
    public:
        using ShaderCompileEventCallback = std::function<void(std::string_view shaderName, std::string_view entryPoint, bool cacheHit)>;

        KITE_API static RHIShaderCompiler& Get();

        KITE_API RHIShaderCompiler();
        KITE_API ~RHIShaderCompiler();

        RHIShaderCompiler(const RHIShaderCompiler&) = delete;
        RHIShaderCompiler& operator=(const RHIShaderCompiler&) = delete;

        // Initialize DXC Compiler and runtime dependencies
        KITE_API bool Init();

        // Release DXC Compiler resources
        KITE_API void Shutdown();

        bool IsInitialized() const {
            std::scoped_lock lock(m_Mutex);
            return m_Initialized;
        }

        // Compile HLSL source string to target bytecode (DXIL or SPIR-V)
        KITE_API RHIShaderCompileResult Compile(const RHIShaderCompileDesc& desc);
        // Expand includes/macros using the same DXC include handler and source directory.
        KITE_API bool Preprocess(const RHIShaderCompileDesc& desc, std::string& source, std::string& error);

        // Compile HLSL shader file from disk
        KITE_API RHIShaderCompileResult CompileFromFile(const std::filesystem::path& filepath, const RHIShaderCompileDesc& desc);

        // Compile shader targeting the currently active RHI backend (D3D12 -> DXIL, Vulkan -> SPIR-V)
        KITE_API RHIShaderCompileResult CompileForActiveBackend(const RHIShaderCompileDesc& desc);

        // Default shader cache directory (outside project/source assets)
        std::filesystem::path GetDefaultCacheDirectory() const {
            std::scoped_lock lock(m_Mutex);
            return m_DefaultCacheDirectory;
        }
        void SetDefaultCacheDirectory(const std::filesystem::path& dir) {
            std::scoped_lock lock(m_Mutex);
            m_DefaultCacheDirectory = dir;
        }

        // Extract recursive #include dependencies for dependency tracking
        KITE_API static std::vector<std::filesystem::path> ExtractIncludeDependencies(
            const std::filesystem::path& filepath,
            const std::vector<std::string>& includeDirs = {});

        // Compute deterministic cache file path for given shader file and compile parameters
        KITE_API std::filesystem::path ComputeCachePath(const std::filesystem::path& sourcePath,
                                               const RHIShaderCompileDesc& desc,
                                               const std::filesystem::path& cacheDir = {}) const;

        // Compile HLSL shader file with automated bytecode caching & last_write_time dependency validation
        // Returns cached bytecode if cache file is newer than source file and its include dependencies.
        KITE_API RHIShaderCompileResult LoadOrCompileFromFile(const std::filesystem::path& filepath,
                                                    const RHIShaderCompileDesc& desc,
                                                    const std::filesystem::path& cacheDir = {},
                                                    bool forceRecompile = false);

        // Compile or load cached shader targeting the active RHI backend (D3D12 -> DXIL, Vulkan -> SPIR-V)
        KITE_API RHIShaderCompileResult LoadOrCompileForActiveBackend(const std::filesystem::path& filepath,
                                                           const RHIShaderCompileDesc& desc,
                                                           const std::filesystem::path& cacheDir = {},
                                                           bool forceRecompile = false);

        // Invalidate specific cached bytecode
        KITE_API bool InvalidateCache(const std::filesystem::path& sourcePath,
                             const RHIShaderCompileDesc& desc,
                             const std::filesystem::path& cacheDir = {});

        // Clear all cached shader bytecode files (.dxil and .spv) in cache directory
        KITE_API size_t ClearCache(const std::filesystem::path& cacheDir = {});

        // Content-addressed prewarmed .kiteshader VFS cache lookup (zero DXC dependency on hit)
        KITE_API SHA256Digest ComputeIncludesHash(const RHIShaderCompileDesc& desc) const;
        KITE_API SHA256Digest ComputeContentKey(const RHIShaderCompileDesc& desc) const;
        KITE_API std::string GetPrewarmedVirtualPath(const RHIShaderCompileDesc& desc) const;
        KITE_API bool TryLoadPrewarmed(const RHIShaderCompileDesc& desc, RHIShaderCompileResult& outResult) const;

        void SetAllowDXCFallback(bool allow) {
            std::scoped_lock lock(m_Mutex);
            m_AllowDXCFallback = allow;
        }
        bool IsDXCFallbackAllowed() const {
            std::scoped_lock lock(m_Mutex);
            return m_AllowDXCFallback;
        }

        void SetWritePrewarmOnCompile(bool enable) {
            std::scoped_lock lock(m_Mutex);
            m_WritePrewarmOnCompile = enable;
        }
        bool IsWritePrewarmOnCompile() const {
            std::scoped_lock lock(m_Mutex);
            return m_WritePrewarmOnCompile;
        }

        void SetPrewarmDirectory(std::string virtualDir) {
            std::scoped_lock lock(m_Mutex);
            m_PrewarmDirectory = std::move(virtualDir);
        }
        std::string GetPrewarmDirectory() const {
            std::scoped_lock lock(m_Mutex);
            return m_PrewarmDirectory;
        }

        uint64_t GetPrewarmHitCount() const {
            return m_PrewarmHitCount.load(std::memory_order_relaxed);
        }
        KITE_API uint64_t GetDiskCacheHitCount() const {
            return m_DiskCacheHitCount.load(std::memory_order_relaxed);
        }
        uint64_t GetDXCCompileCount() const {
            return m_DXCCompileCount.load(std::memory_order_relaxed);
        }
        void ResetStats() {
            m_PrewarmHitCount.store(0, std::memory_order_relaxed);
            m_DiskCacheHitCount.store(0, std::memory_order_relaxed);
            m_DXCCompileCount.store(0, std::memory_order_relaxed);
        }

        // Local persistent .kiteshader disk cache (for development / Editor sessions; bypassed under StrictPackageMode or !AllowDXCFallback)
        KITE_API static std::filesystem::path GetDefaultDiskCacheDirectory();
        KITE_API void SetDiskCacheEnabled(bool enable);
        KITE_API bool IsDiskCacheEnabled() const;
        KITE_API void SetDiskCacheDirectory(const std::filesystem::path& dir);
        KITE_API std::filesystem::path GetDiskCacheDirectory() const;

        KITE_API void SetCompileEventCallback(ShaderCompileEventCallback callback);

        // Extract shader reflection directly from compiled shader reflection blob or DXIL container
        KITE_API RHIShaderReflection Reflect(const void* reflectionData, size_t reflectionSize, RHIShaderStage stage, RHIShaderFormat format, const std::string& entryPoint = "main");

        // Extract shader reflection from compiled bytecode
        KITE_API RHIShaderReflection Reflect(const RHIShaderBytecode& bytecode);

        // Extract shader reflection directly from HLSL source description
        KITE_API RHIShaderReflection ReflectFromSource(const RHIShaderCompileDesc& desc);

        // Inspect compiled bytecode (DXIL or SPIR-V) for real instruction, texture-op,
        // temporary-register (DXIL only), and non-system stage input counters.
        KITE_API static RHIShaderBytecodeStats InspectBytecodeStats(const RHIShaderBytecode& bytecode);

        // Convert shader stage enum to DXC profile target string (e.g. "vs_6_0", "ps_6_0", "cs_6_0")
        KITE_API static std::string GetProfileTarget(RHIShaderStage stage, const std::string& shaderModel = "6_0");

        // Convert RHIShaderStage to nri::StageBits
        KITE_API static nri::StageBits StageToNRI(RHIShaderStage stage);

        // String representation of shader format
        KITE_API static const char* FormatToString(RHIShaderFormat format);

        // String representation of shader stage
        KITE_API static const char* StageToString(RHIShaderStage stage);

    private:
        struct DxcWorkerContext {
            void* Utils = nullptr;          // IDxcUtils*
            void* Compiler = nullptr;       // IDxcCompiler3*
            void* IncludeHandler = nullptr; // IDxcIncludeHandler*
        };

        class ScopedDxcWorker;
        friend class ScopedDxcWorker;

        KITE_API bool LoadDXCLibrary();
        bool CreateWorkerContext(DxcWorkerContext& outWorker);
        void DestroyWorkerContext(DxcWorkerContext& worker);
        bool TryLoadPrewarmedWithKey(const RHIShaderCompileDesc& desc,
                                     const SHA256Digest& contentKey,
                                     const std::string& prewarmDir,
                                     RHIShaderCompileResult& outResult) const;
        bool TryLoadDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                     const SHA256Digest& contentKey,
                                     const std::filesystem::path& diskCacheDir,
                                     RHIShaderCompileResult& outResult) const;
        void SaveDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                  const SHA256Digest& contentKey,
                                  const std::filesystem::path& diskCacheDir,
                                  const RHIShaderBytecode& bytecode,
                                  const RHIShaderReflection& reflection) const;
        void NotifyCompileEvent(std::string_view shaderName, std::string_view entryPoint, bool cacheHit) const;
        RHIShaderReflection ReflectWithUtils(void* dxcUtils,
                                             const void* reflectionData,
                                             size_t reflectionSize,
                                             RHIShaderStage stage,
                                             RHIShaderFormat format,
                                             const std::string& entryPoint) const;
        RHIShaderReflection ReflectFromSourceWithWorker(const DxcWorkerContext& worker,
                                                        const RHIShaderCompileDesc& desc) const;

    private:
        mutable std::recursive_mutex m_Mutex;
        bool m_Initialized = false;
        bool m_AllowDXCFallback = true;
        bool m_WritePrewarmOnCompile = false;
        bool m_DiskCacheEnabled = true;
        std::string m_PrewarmDirectory = "shaders/compiled";
        std::filesystem::path m_DiskCacheDirectory;
        mutable std::atomic<uint64_t> m_PrewarmHitCount{0};
        mutable std::atomic<uint64_t> m_DiskCacheHitCount{0};
        mutable std::atomic<uint64_t> m_DXCCompileCount{0};
        std::filesystem::path m_DefaultCacheDirectory = std::filesystem::temp_directory_path() / "KiteEngine" / "ShaderCache";
        void* m_DxcDll = nullptr;
        void* m_DxilDll = nullptr;
        void* m_DxcCreateInstanceFn = nullptr;
        void* m_DxcUtils = nullptr;          // IDxcUtils*
        void* m_DxcCompiler = nullptr;       // IDxcCompiler3*
        void* m_DxcIncludeHandler = nullptr; // IDxcIncludeHandler*
        mutable std::mutex m_WorkerPoolMutex;
        std::condition_variable m_WorkerIdleCv;
        std::vector<DxcWorkerContext> m_IdleDxcWorkers;
        size_t m_ActiveDxcWorkers = 0;
        mutable std::mutex m_EventCallbackMutex;
        ShaderCompileEventCallback m_CompileEventCallback;
    };

}
