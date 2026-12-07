#pragma once

#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite::RHI {

    enum class RHISkinningMode : uint8_t {
        LBS = 0,
        DualQuaternion = 1,
        HybridLBSDQS = 2
    };

    struct alignas(16) RHISkinnedDrawConstants {
        uint32_t CurrPaletteOffset = 0;
        uint32_t PrevPaletteOffset = 0;
        uint32_t JointCount = 0;
        uint32_t Flags = 0;
        uint32_t MorphDeltaBaseOffset = 0;
        uint32_t MorphActiveWeightOffset = 0;
        uint32_t MorphActiveCount = 0;
        uint32_t MorphReserved = 0;
    };
    static_assert(sizeof(RHISkinnedDrawConstants) == 32, "RHISkinnedDrawConstants must be 32 bytes");

    struct RHISkinMorphParams {
        uint32_t MorphDeltaBaseOffset = 0;
        std::span<const RHIMorphActiveWeight> ActiveWeights{};
        bool HasPrevMorphWeights = false;
    };

    struct RHISkinPaletteAllocation {
        uint32_t CurrJointOffset = 0;
        uint32_t PrevJointOffset = 0;
        uint32_t JointCount = 0;
        uint32_t DrawCBOffsetBytes = 0;
        uint32_t MorphDeltaBaseOffset = 0;
        uint32_t MorphActiveWeightOffset = 0;
        uint32_t MorphActiveCount = 0;
        uint32_t Flags = 0;
        bool Valid = false;
    };

    struct RHISkinningPalettePoolDesc {
        uint32_t MinSlots = 3;
        uint32_t MaxSlots = 8;
        uint32_t InitialJointCapacity = 4096;
        uint32_t InitialDrawCapacity = 256;
        std::string DebugName = "SkinningPalettePool";
    };

    // Frame-token-synchronized ring owning per-frame StructuredBuffer<float4> bone palettes (t0, space6)
    // and 256B-aligned dynamic Root CBV slices (RHISkinnedDrawConstants).
    class RHISkinningPalettePool {
    public:
        static constexpr uint32_t kMaxSupportedJointsPerActor = 1024;
        static constexpr uint32_t kFloat4sPerJoint = 3; // 48-byte 3x4 affine row stride
        static constexpr uint32_t kDrawConstantSliceBytes = 256;
        static constexpr uint32_t kSkinFlagHasMotionHistory = 1u << 0;
        static constexpr uint32_t kSkinFlagEnabled = 1u << 1;
        static constexpr uint32_t kSkinFlagMorphEnabled = 1u << 2;
        static constexpr uint32_t kSkinFlagPrevMorphValid = 1u << 3;
        static constexpr uint32_t kSkinFlagDualQuaternion = 1u << 4;
        static constexpr uint32_t kSkinFlagHybridLBSDQS = 1u << 5;
        static constexpr uint32_t kMaxActiveMorphTargetsPerDraw = 32u;

        RHISkinningPalettePool() = default;
        ~RHISkinningPalettePool() { Shutdown(); }

        RHISkinningPalettePool(const RHISkinningPalettePool&) = delete;
        RHISkinningPalettePool& operator=(const RHISkinningPalettePool&) = delete;
        RHISkinningPalettePool(RHISkinningPalettePool&&) noexcept = default;
        RHISkinningPalettePool& operator=(RHISkinningPalettePool&&) noexcept = default;

        KITE_API static bool ValidateJointCount(uint32_t jointCount, std::string* outDiagnostic = nullptr);

        // Packs 3x4 affine row joint palettes into 48B Dual Quaternion entries:
        // [0] = q_real (xyzw), [1] = q_dual (xyzw), [2] = (scale.xyz, hybridBlendFactor).
        KITE_API static void PackDualQuaternionPalette(std::span<const glm::vec4> rows3x4,
                                                       uint32_t jointCount,
                                                       float hybridBlendFactor,
                                                       std::vector<glm::vec4>& outDqsFloat4s);

        KITE_API bool Init(const RHISkinningPalettePoolDesc& desc = {});
        KITE_API void Shutdown();
        KITE_API bool IsValid() const;

        // Acquires an idle ring slot and resets CPU staging cursors (joint 0 = identity, draw 0 = disabled/bind).
        KITE_API bool BeginFrame();

        // Resets CPU staging cursors only (useful for device-free CPU tests).
        KITE_API void ResetStaging();

        // Stages an actor's current & previous 3x4 row palettes into CPU staging buffers and returns offsets.
        // Deduplicates prevRows when !hasMotionHistory, empty, or byte-identical to currRows.
        KITE_API RHISkinPaletteAllocation AppendActorPalette(std::span<const glm::vec4> currRows3x4,
                                                    std::span<const glm::vec4> prevRows3x4,
                                                    uint32_t jointCount,
                                                    bool hasMotionHistory,
                                                    std::string* outDiagnostic = nullptr,
                                                    const RHISkinMorphParams* morphParams = nullptr,
                                                    RHISkinningMode skinningMode = RHISkinningMode::LBS,
                                                    float hybridDqsBlendFactor = 0.5f);

        // Ensures the active GPU slot buffers fit staged data and uploads contiguous ranges to HostUpload VRAM.
        KITE_API bool FlushToGPU();

        // Stamps the active slot with the queue submission token to prevent cross-frame aliasing.
        KITE_API void EndFrame(RHICompletionToken token);

        KITE_API const RHIBuffer* GetActivePaletteBuffer() const;
        KITE_API nri::Descriptor* GetActivePaletteSRV() const;
        KITE_API const RHIBuffer* GetActiveDrawConstantsBuffer() const;
        KITE_API nri::Descriptor* GetActiveDrawConstantsCBV() const;
        KITE_API const RHIBuffer* GetActiveMorphWeightsBuffer() const;
        KITE_API nri::Descriptor* GetActiveMorphWeightsSRV() const;

        size_t GetActiveSlotIndex() const { return m_ActiveSlot; }
        KITE_API uint64_t GetActiveSlotGeneration() const;
        uint32_t GetSlotCount() const { return static_cast<uint32_t>(m_Slots.size()); }
        uint32_t GetStagedJointCount() const { return static_cast<uint32_t>(m_StagingFloat4s.size() / kFloat4sPerJoint); }
        uint32_t GetActiveJointCapacity() const {
            return (m_Initialized && m_ActiveSlot < m_Slots.size()) ? m_Slots[m_ActiveSlot].JointCapacity : 0u;
        }
        uint32_t GetStagedDrawCount() const { return m_StagedDrawCount; }
        uint64_t GetEpoch() const { return m_DeviceEpoch; }
        const std::vector<glm::vec4>& GetStagedPaletteData() const { return m_StagingFloat4s; }
        const std::vector<uint8_t>& GetStagedDrawData() const { return m_StagingDrawBytes; }

    private:
        struct Slot {
            RHIBuffer PaletteBuffer;
            RHIBuffer DrawConstantsBuffer;
            RHIBuffer MorphWeightsBuffer;
            uint32_t JointCapacity = 0;
            uint32_t DrawCapacity = 0;
            uint32_t MorphWeightCapacity = 0;
            uint64_t Generation = 0;
            RHICompletionToken LastUsedToken{};
            bool NeedsCompletionStamp = false;
        };

        bool InitSlotBuffers(size_t slotIndex, uint32_t jointCap, uint32_t drawCap, uint32_t morphWeightCap = 0u);
        static bool IsSlotBusy(RHIDevice& device, const Slot& slot);

        RHISkinningPalettePoolDesc m_Desc{};
        std::vector<Slot> m_Slots;
        size_t m_ActiveSlot = 0;
        uint64_t m_DeviceEpoch = 0;
        bool m_Initialized = false;

        std::vector<glm::vec4> m_StagingFloat4s;
        std::vector<uint8_t> m_StagingDrawBytes;
        std::vector<RHIMorphActiveWeight> m_StagingMorphWeights;
        uint32_t m_StagedDrawCount = 0;
    };

}
