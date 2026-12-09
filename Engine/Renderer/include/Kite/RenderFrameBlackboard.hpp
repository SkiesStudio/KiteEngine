#pragma once

#include <Kite/Export.hpp>
#include <Kite/TrackedTempArena.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace Kite {

    /**
     * @brief Fixed-capacity, type-indexed per-frame blackboard backed by a frame scratch arena
     *        or an inline stack buffer so steady-state frames perform zero heap allocations.
     */
    class RenderFrameBlackboard {
    public:
        static constexpr size_t kSlotCapacity = 64u;
        static constexpr size_t kSlotMask = kSlotCapacity - 1u;
        static constexpr size_t kInlineStorageBytes = 8192u;

        explicit RenderFrameBlackboard(TrackedTempArena* arena = nullptr) noexcept
            : m_Arena(arena) {}

        ~RenderFrameBlackboard() {
            Reset(nullptr);
        }

        RenderFrameBlackboard(const RenderFrameBlackboard&) = delete;
        RenderFrameBlackboard& operator=(const RenderFrameBlackboard&) = delete;
        RenderFrameBlackboard(RenderFrameBlackboard&&) = delete;
        RenderFrameBlackboard& operator=(RenderFrameBlackboard&&) = delete;

        template<typename T>
        static constexpr uint64_t TypeHash() noexcept {
#if defined(_MSC_VER)
            constexpr std::string_view kSig = __FUNCSIG__;
#else
            constexpr std::string_view kSig = __PRETTY_FUNCTION__;
#endif
            uint64_t h = 14695981039346656037ull;
            for (const char c : kSig) {
                h ^= static_cast<uint8_t>(c);
                h *= 1099511628211ull;
            }
            return h == 0ull ? 1ull : h;
        }

        void Reset(TrackedTempArena* arena = nullptr) noexcept {
            for (size_t i = m_DestructCount; i > 0u; --i) {
                const uint16_t slotIdx = m_DestructOrder[i - 1u];
                Slot& s = m_Slots[slotIdx];
                if (s.Ptr && s.Destroy) {
                    s.Destroy(s.Ptr);
                }
            }
            m_Slots = {};
            m_DestructOrder = {};
            m_EntryCount = 0u;
            m_DestructCount = 0u;
            m_InlineOffset = 0u;
            FreeOverflowBlocks();
            m_Arena = arena;
        }

        template<typename T, typename... Args>
        T& Emplace(Args&&... args) {
            constexpr uint64_t hash = TypeHash<T>();
            if (Slot* existing = FindSlotMutable(hash)) {
                T* typed = static_cast<T*>(existing->Ptr);
                if constexpr (!std::is_trivially_destructible_v<T>) {
                    typed->~T();
                }
                ::new (static_cast<void*>(typed)) T(std::forward<Args>(args)...);
                return *typed;
            }

            void* raw = AllocateRaw(sizeof(T), alignof(T));
            T* typed = ::new (raw) T(std::forward<Args>(args)...);
            InsertSlot(hash, typed, std::is_trivially_destructible_v<T> ? nullptr : &DestroyTyped<T>);
            return *typed;
        }

        template<typename T>
        T& GetOrEmplace() {
            if (T* existing = Find<T>()) {
                return *existing;
            }
            return Emplace<T>();
        }

        template<typename T>
        T* Find() noexcept {
            const Slot* s = FindSlot(TypeHash<T>());
            return s ? static_cast<T*>(s->Ptr) : nullptr;
        }

        template<typename T>
        const T* Find() const noexcept {
            const Slot* s = FindSlot(TypeHash<T>());
            return s ? static_cast<const T*>(s->Ptr) : nullptr;
        }

        template<typename T>
        bool Has() const noexcept {
            return FindSlot(TypeHash<T>()) != nullptr;
        }

        size_t EntryCount() const noexcept { return m_EntryCount; }
        size_t InlineUsedBytes() const noexcept { return m_InlineOffset; }

    private:
        struct Slot {
            uint64_t Hash = 0ull;
            void* Ptr = nullptr;
            void (*Destroy)(void*) = nullptr;
        };

        struct OverflowBlock {
            void* Ptr = nullptr;
            size_t Align = 64u;
        };

        template<typename T>
        static void DestroyTyped(void* ptr) noexcept {
            static_cast<T*>(ptr)->~T();
        }

        void* AllocateRaw(size_t bytes, size_t alignment) {
            const size_t align = (std::max)(alignof(std::max_align_t), alignment);
            const size_t size = (std::max)(size_t{ 1u }, bytes);
            if (m_Arena) {
                return m_Arena->Allocate(size, align);
            }
            const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(m_InlineBuffer.data());
            const uintptr_t curAddr = baseAddr + m_InlineOffset;
            const uintptr_t alignedAddr = (curAddr + align - 1u) & ~(static_cast<uintptr_t>(align) - 1u);
            const size_t nextOffset = static_cast<size_t>(alignedAddr - baseAddr) + size;
            if (nextOffset <= kInlineStorageBytes) {
                m_InlineOffset = nextOffset;
                return reinterpret_cast<void*>(alignedAddr);
            }
            const size_t clampedAlign = (std::max)(size_t{ 64u }, align);
            void* ptr = ::operator new(size, std::align_val_t{ clampedAlign });
            m_OverflowBlocks.push_back({ ptr, clampedAlign });
            return ptr;
        }

        void FreeOverflowBlocks() noexcept {
            for (const auto& blk : m_OverflowBlocks) {
                ::operator delete(blk.Ptr, std::align_val_t{ blk.Align });
            }
            m_OverflowBlocks.clear();
        }

        const Slot* FindSlot(uint64_t hash) const noexcept {
            if (m_EntryCount == 0u) return nullptr;
            size_t idx = static_cast<size_t>(hash) & kSlotMask;
            for (size_t step = 0u; step < kSlotCapacity; ++step) {
                const Slot& s = m_Slots[idx];
                if (s.Hash == 0ull) return nullptr;
                if (s.Hash == hash) return &s;
                idx = (idx + 1u) & kSlotMask;
            }
            return nullptr;
        }

        Slot* FindSlotMutable(uint64_t hash) noexcept {
            if (m_EntryCount == 0u) return nullptr;
            size_t idx = static_cast<size_t>(hash) & kSlotMask;
            for (size_t step = 0u; step < kSlotCapacity; ++step) {
                Slot& s = m_Slots[idx];
                if (s.Hash == 0ull) return nullptr;
                if (s.Hash == hash) return &s;
                idx = (idx + 1u) & kSlotMask;
            }
            return nullptr;
        }

        void InsertSlot(uint64_t hash, void* ptr, void (*destroyFn)(void*)) noexcept {
            size_t idx = static_cast<size_t>(hash) & kSlotMask;
            for (size_t step = 0u; step < kSlotCapacity; ++step) {
                Slot& s = m_Slots[idx];
                if (s.Hash == 0ull) {
                    s.Hash = hash;
                    s.Ptr = ptr;
                    s.Destroy = destroyFn;
                    ++m_EntryCount;
                    if (destroyFn && m_DestructCount < kSlotCapacity) {
                        m_DestructOrder[m_DestructCount++] = static_cast<uint16_t>(idx);
                    }
                    return;
                }
                idx = (idx + 1u) & kSlotMask;
            }
        }

        TrackedTempArena* m_Arena = nullptr;
        std::array<Slot, kSlotCapacity> m_Slots{};
        std::array<uint16_t, kSlotCapacity> m_DestructOrder{};
        size_t m_EntryCount = 0u;
        size_t m_DestructCount = 0u;
        alignas(64) std::array<uint8_t, kInlineStorageBytes> m_InlineBuffer{};
        size_t m_InlineOffset = 0u;
        std::vector<OverflowBlock> m_OverflowBlocks;
    };

    // =========================================================================
    // Canonical RDG Domain Blackboard Structs (M36B-C1.1)
    // =========================================================================

    struct BlackboardBaseTargets {
        struct ColorSlot {
            RHI::RHITexture* Tex = nullptr;
            RenderGraph::Resource Res = UINT32_MAX;
            nri::Texture* Native = nullptr;
            nri::Descriptor* RTV = nullptr;
        };

        uint32_t Width = 1u;
        uint32_t Height = 1u;
        uint8_t SampleCount = 1u;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DisplayColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;

        bool PreserveColor = false;
        bool PreserveDepth = false;
        bool ClearDepthSubRect = false;
        bool CaptureActive = false;
        bool PlanarActive = false;
        bool ReverseWinding = false;
        bool CaptureLinearHdr = false;
        bool AllowCaptureTransparent = false;
        bool AllowCaptureParticlesAndOverlays = false;
        bool UseMSAA = false;
        bool UseToneMap = false;
        bool UseFXAA = false;
        bool UseTransientIntermediates = false;
        bool SceneDepthHasSRV = false;
        bool CopyRefraction = false;
        bool TransparentNeedsRefraction = false;
        bool CopyVFXDepth = false;
        bool NeedsTransientOpaqueDepth = false;
        bool NeedsTransientOpaqueColor = false;
        bool NeedsTransientFXAA = false;
        bool PostOpaqueNeedsOwnDepth = false;
        uint32_t PreTransparentSwaps = 0u;
        bool IsSubCaptureView = false;

        uint64_t ViewKey = 0ull;
        uint64_t DeviceEpoch = 0ull;

        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource Output = UINT32_MAX;
        RenderGraph::Resource HDR = UINT32_MAX;
        RenderGraph::Resource FXAA = UINT32_MAX;
        RenderGraph::Resource SceneNormal = UINT32_MAX;
        RenderGraph::Resource BaseSceneColorRes = UINT32_MAX;
        RenderGraph::Resource OpaqueColor = UINT32_MAX;
        RenderGraph::Resource OpaqueDepth = UINT32_MAX;
        RenderGraph::Resource CaptureOriented = UINT32_MAX;
        RenderGraph::Resource CaptureCubemap = UINT32_MAX;

        nri::Texture* BaseSceneTargetTexture = nullptr;
        nri::Descriptor* BaseSceneTargetRTV = nullptr;
        RHI::RHITexture* SceneDepthWrapper = nullptr;
        RHI::RHITexture* OpaqueSceneColorTex = nullptr;
        RHI::RHITexture* OpaqueSceneDepthTex = nullptr;
        RHI::RHITexture* IntermediateFXAATex = nullptr;
        ColorSlot ForwardOutSlot{};
    };
    static_assert(std::is_trivially_destructible_v<BlackboardBaseTargets>,
                  "BlackboardBaseTargets must remain trivially destructible");

    struct BlackboardVisibility {
        bool ExplicitVisRequested = false;
        bool EarlyHasNaniteDeformOptIn = false;
        bool WorldHasAdmittedMeshlets = false;
        bool UseVisibilityBuffer = false;
        bool WantVisBufferGBuffer = false;
        bool WantVisBufferSW = false;
        bool SWUsesBufferFallback = false;
        bool EnableNaniteVisualize = false;

        std::array<RHI::RHITexture*, 4> VisGBufferTex{};
        RHI::RHITexture* VisBuffer64ImageTex = nullptr;
        RHI::RHIBuffer* VisBuffer64Buf = nullptr;
        RenderGraph::Resource VisReceiverNormalRes = UINT32_MAX;
        const RHI::RHITexture* VisReceiverNormalTex = nullptr;
        RenderGraph::Resource VisReceiverMotionRes = UINT32_MAX;
        const RHI::RHITexture* VisReceiverMotionTex = nullptr;

        bool UseDecals = false;
        bool NeedDecalZeroClear = false;
        bool DecalHashActiveThisFrame = false;
        RHI::RHITexture* Stage1GeomNormalTex = nullptr;
        RHI::RHITexture* Stage1LayerMaskTex = nullptr;
        RHI::RHITexture* DecalDBufferBaseColorTex = nullptr;
        RHI::RHITexture* DecalDBufferNormalTex = nullptr;
        RHI::RHITexture* DecalDBufferRoughMetalTex = nullptr;
        RHI::RHITexture* DecalCorrespondenceTex = nullptr;
        RHI::RHITexture* PrevDecalCorrespondenceTex = nullptr;

        RenderGraph::Resource Stage1GeomNormalRes = UINT32_MAX;
        RenderGraph::Resource Stage1LayerMaskRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferBaseColorRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferNormalRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferRoughMetalRes = UINT32_MAX;
        RenderGraph::Resource DecalCorrespondenceRes = UINT32_MAX;
        RenderGraph::Resource PrevDecalCorrespondenceRes = UINT32_MAX;

        bool GeometrySurfaceReady = false;
        bool UseSurfaceNormalPrepass = false;
        bool UsePostOpaqueSurfaceNormal = false;
        bool UseSurfaceNormal = false;
        bool UseForwardDepthPrepass = false;
        const char* NormalPassName = "SurfaceNormal";
        uint32_t ActiveBindlessTier = 0u;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardVisibility>,
                  "BlackboardVisibility must remain trivially destructible");

    struct BlackboardShadow {
        bool HasIsolatedVSMState = false;
        bool UseVSM = false;
        bool VSMExhaustionFallback = false;
        bool ShadowRasterActive = false;
        uint32_t ActiveDirectionalClipmaps = 0u;
        uint32_t ActiveLocalVSMViews = 0u;
        uint32_t DirtyTileCount = 0u;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardShadow>,
                  "BlackboardShadow must remain trivially destructible");

    struct BlackboardLighting {
        using ColorSlot = BlackboardBaseTargets::ColorSlot;

        bool UseClusteredLighting = false;
        bool UseGTAO = false;
        bool UseSSS = false;
        bool UseSSR = false;
        bool UseRTReflections = false;
        bool UseHiZVisual = false;
        bool NeedHiZ = false;
        bool UsePlanarResolve = false;
        bool UseDDGI = false;
        bool UseRTShadows = false;
        bool UseReflectionMRTAtSetup = false;

        uint32_t HiZLevelCount = 0u;
        uint32_t VisLevel = 0u;

        RenderGraph::Resource GTAODepth = UINT32_MAX;
        RenderGraph::Resource GTAOStorage = UINT32_MAX;
        RenderGraph::Resource GTAOResolvedStorage = UINT32_MAX;
        RenderGraph::Resource SSRStorage = UINT32_MAX;
        RenderGraph::Resource ReflectionEnvironment = UINT32_MAX;
        RenderGraph::Resource ReflectionResponse = UINT32_MAX;
        RenderGraph::Resource SSSDiffuseRes = UINT32_MAX;
        RenderGraph::Resource SSSControlRes = UINT32_MAX;
        RenderGraph::Resource SSSCrispRes = UINT32_MAX;
        RenderGraph::Resource SSSTempRes = UINT32_MAX;
        RenderGraph::Resource PlanarColorResource = UINT32_MAX;

        RHI::RHITexture* PlanarColorTex = nullptr;
        RHI::RHITexture* SubsurfaceTempTex = nullptr;
        RHI::RHITexture* ScreenStorageTex = nullptr;

        std::array<RHI::RHITexture*, 4> SSRColorTargets{};
        std::array<RenderGraph::Resource, 4> SSRColorResources{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
        uint32_t SSRColorResourceCount = 0u;
        std::array<RenderGraph::Resource, 16> HiZResources{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX
        };
        uint32_t HiZResourceCount = 0u;

        RHI::RHITexture* DDGIIrradTex = nullptr;
        RHI::RHITexture* DDGIDistTex = nullptr;
        uint64_t DDGIStartMatGen = 0ull;
        uint64_t DDGIHash = 0ull;
        bool DDGIResetSeed = false;
        bool DDGINeedsClearPass = false;
        DDGIContract::DDGIScrollStep DDGIScrollStep{};
        RenderGraph::Resource DDGICaptureColorRes = UINT32_MAX;
        RenderGraph::Resource DDGICaptureDepthRes = UINT32_MAX;
        RenderGraph::Resource DDGIOutput = UINT32_MAX;
        RenderGraph::Resource DDGIDistanceOutput = UINT32_MAX;

        ColorSlot SSSInSlot{};
        ColorSlot SSSOutSlot{};
        bool SSSNeedsColorCopy = false;
        bool SSSNeedsDepthCopy = false;
        RHI::RHITexture* SSSDepthTex = nullptr;
        RenderGraph::Resource SSSDepthRes = UINT32_MAX;

        ColorSlot SSRInSlot{};
        ColorSlot SSROutSlot{};
        bool SSRNeedsColorCopy = false;
        bool SSRNeedsDepthCopy = false;
        RHI::RHITexture* SSRDepthTex = nullptr;
        RenderGraph::Resource SSRDepthRes = UINT32_MAX;

        ColorSlot PlanarInSlot{};
        ColorSlot PlanarOutSlot{};
        bool PlanarNeedsColorCopy = false;
        bool PlanarNeedsDepthCopy = false;
        RHI::RHITexture* PlanarDepthTex = nullptr;
        RenderGraph::Resource PlanarDepthRes = UINT32_MAX;
        RenderGraph::Resource RTShadowMaskRes = UINT32_MAX;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardLighting>,
                  "BlackboardLighting must remain trivially destructible");

    struct BlackboardPostProcess {
        using ColorSlot = BlackboardBaseTargets::ColorSlot;

        bool UseFog = false;
        bool InjectFogShadows = false;
        RHI::RHITexture* FroxelScatteringTex = nullptr;
        RHI::RHITexture* FroxelIntegratedTex = nullptr;
        RHI::RHITexture* FogHistoryRead = nullptr;
        RHI::RHITexture* FogHistoryWrite = nullptr;
        RenderGraph::Resource FogHistoryInput = UINT32_MAX;
        RenderGraph::Resource FogHistoryOutput = UINT32_MAX;
        RenderGraph::Resource FogScattering = UINT32_MAX;
        RenderGraph::Resource FogIntegrated = UINT32_MAX;
        RenderGraph::Resource FogResolved = UINT32_MAX;
        ColorSlot FogInSlot{};
        ColorSlot FogOutSlot{};
        bool FogNeedsColorCopy = false;
        bool FogNeedsDepthCopy = false;
        RHI::RHITexture* FogDepthTex = nullptr;
        RenderGraph::Resource FogDepthRes = UINT32_MAX;

        bool RefractionNeedsDepthCopy = false;
        bool HasVFXPre = false;
        bool HasVFXPost = false;
        RHI::RHITexture* VFXPreDepthTex = nullptr;
        RenderGraph::Resource VFXPreDepthRes = UINT32_MAX;
        bool VFXPreCopyDepth = false;
        RHI::RHITexture* VFXPostDepthTex = nullptr;
        RenderGraph::Resource VFXPostDepthRes = UINT32_MAX;
        bool VFXPostCopyDepth = false;

        bool UseVelocity = false;
        bool UseReactive = false;
        RHI::RHITexture* VelocityTex = nullptr;
        RHI::RHITexture* MotionPreviousDepth = nullptr;
        RHI::RHITexture* ReactiveTex = nullptr;
        RenderGraph::Resource VelocityTarget = UINT32_MAX;
        RenderGraph::Resource MotionDepth = UINT32_MAX;
        RenderGraph::Resource ReactiveTarget = UINT32_MAX;

        bool UseTAA = false;
        bool UseBloom = false;
        bool UseAutoExposure = false;
        bool ResetAutoExposure = false;
        RHI::RHITexture* History0 = nullptr;
        RHI::RHITexture* History1 = nullptr;
        RHI::RHITexture* HistoryDepth = nullptr;
        RHI::RHITexture* HistoryRead = nullptr;
        RHI::RHITexture* HistoryWrite = nullptr;
        RenderGraph::Resource TAAHistoryRead = UINT32_MAX;
        RenderGraph::Resource TAAHistoryWrite = UINT32_MAX;
        RenderGraph::Resource TAAHistoryDepth = UINT32_MAX;

        std::array<RHI::RHITexture*, 6> BloomTargets{};
        std::array<RenderGraph::Resource, 6> BloomResources{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX
        };

        RHI::RHITexture* AEInputTex = nullptr;
        RenderGraph::Resource AEInputRes = UINT32_MAX;
        bool AENeedsCopy = false;
        RHI::RHITexture* BloomInputTex = nullptr;
        RenderGraph::Resource BloomInputRes = UINT32_MAX;
        RHI::RHITexture* BloomOutputTex = nullptr;
        RenderGraph::Resource BloomOutputRes = UINT32_MAX;
        bool BloomNeedsCopy = false;

        bool TAANeedsSourceCopy = false;
        bool TAANeedsDepthCopy = false;
        bool TAACopyColorToScene = false;
        RHI::RHITexture* TAAInputTex = nullptr;
        RenderGraph::Resource TAAInputRes = UINT32_MAX;
        RHI::RHITexture* TAADepthTex = nullptr;
        RenderGraph::Resource TAADepthRes = UINT32_MAX;
        RHI::RHITexture* ToneMapInputTex = nullptr;
        RenderGraph::Resource ToneMapInputRes = UINT32_MAX;

        bool UseDOF = false;
        bool UseMotionBlur = false;
        bool DOFNeedsDepthCopy = false;
        bool MotionBlurNeedsDepthCopy = false;
        RHI::RHITexture* DOFInputTex = nullptr;
        RenderGraph::Resource DOFInputRes = UINT32_MAX;
        RHI::RHITexture* DOFDepthTex = nullptr;
        RenderGraph::Resource DOFDepthRes = UINT32_MAX;
        RHI::RHITexture* DOFOutputTex = nullptr;
        RenderGraph::Resource DOFOutputRes = UINT32_MAX;
        RHI::RHITexture* MotionBlurInputTex = nullptr;
        RenderGraph::Resource MotionBlurInputRes = UINT32_MAX;
        RHI::RHITexture* MotionBlurDepthTex = nullptr;
        RenderGraph::Resource MotionBlurDepthRes = UINT32_MAX;
        RHI::RHITexture* MotionBlurOutputTex = nullptr;
        RenderGraph::Resource MotionBlurOutputRes = UINT32_MAX;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardPostProcess>,
                  "BlackboardPostProcess must remain trivially destructible");

    struct BlackboardAtmosphere {
        bool UsePhysicalAtmosphere = false;
        bool UseDynamicSkyIBL = false;
        bool UseVolumetricClouds = false;
        bool UseCloudShadows = false;

        RHI::RHITexture* TransmittanceLUT = nullptr;
        RHI::RHITexture* MultiScatteringLUT = nullptr;
        RHI::RHITexture* SkyViewLUT = nullptr;
        RHI::RHITexture* AerialPerspectiveLUT = nullptr;
        RHI::RHITexture* AerialTransmittanceLUT = nullptr;
        RHI::RHITexture* CloudColorTex = nullptr;
        RHI::RHITexture* CloudPrevColorTex = nullptr;
        RHI::RHITexture* CloudDepthTex = nullptr;
        RHI::RHITexture* CloudShadowMapTex = nullptr;
        RHI::RHITexture* CloudColorTargetTex = nullptr;
        nri::Descriptor* CloudColorTargetRTV = nullptr;
        bool CloudHasHistory = false;
        bool CloudNeedsDepthCopy = false;

        RenderGraph::Resource TransmittanceRes = UINT32_MAX;
        RenderGraph::Resource MultiScatteringRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;
        RenderGraph::Resource AerialPerspectiveRes = UINT32_MAX;
        RenderGraph::Resource AerialTransmittanceRes = UINT32_MAX;
        RenderGraph::Resource DynamicSkyCubeRes = UINT32_MAX;
        RenderGraph::Resource DynamicIBLIrradRes = UINT32_MAX;
        RenderGraph::Resource DynamicIBLPrefilterRes = UINT32_MAX;
        RenderGraph::Resource PublishedDynamicIBLIrradRes = UINT32_MAX;
        RenderGraph::Resource PublishedDynamicIBLPrefilterRes = UINT32_MAX;
        RenderGraph::Resource CloudColorRes = UINT32_MAX;
        RenderGraph::Resource CloudPrevColorRes = UINT32_MAX;
        RenderGraph::Resource CloudTargetRes = UINT32_MAX;
        RenderGraph::Resource CloudDepthRes = UINT32_MAX;
        RenderGraph::Resource CloudShadowMapRes = UINT32_MAX;

        glm::vec4 CloudShadowParams{ 0.0f, 0.0f, 0.0f, 0.0f };
        float AerialPerspectiveMaxDistMeters = 0.0f;
        float AerialPerspectiveStartDistMeters = 0.0f;
        float AerialPerspectiveIntensity = 0.0f;
        float CrepuscularRayIntensity = 0.0f;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardAtmosphere>,
                  "BlackboardAtmosphere must remain trivially destructible");

    struct BlackboardWater {
        bool UseWater = false;
        bool UseOceanClipmap = false;
        bool UseFFT = false;
        bool UseWakeSim = false;
        bool UseCaustics = false;
        bool UsePlanarReflection = false;
        bool UseWaterSSR = false;
        bool UseWaterRTReflection = false;
        bool UseUnderwater = false;
        bool CameraSubmerged = false;
        bool ActiveAsyncCompute = false;
        bool NeedsBackdropCopy = false;
        bool BackdropNeedsDepthCopy = false;
        bool CausticsNeedsDepthCopy = false;
        bool HasSkyViewLUT = false;
        bool HasWaterReflectionTex = false;

        uint32_t Width = 1u;
        uint32_t Height = 1u;
        uint32_t QualityTier = 2u;
        uint32_t FFTResolution = 256u;
        uint32_t WakeGridResolution = 512u;
        float WakeCoverageMeters = 96.0f;
        float PrimaryWaterSurfaceY = 0.0f;
        float PrimaryWaterSwellAmp = 0.45f;
        float PrimaryWaterWetnessHeight = 0.45f;
        float CameraSplitFraction = 0.0f;
        float PrimaryWaterTurbidity = 0.18f;
        glm::vec2 WakeOriginXZ{ -48.0f, -48.0f };
        glm::vec3 PrimaryAbsorptionRGB{ 0.35f, 0.09f, 0.05f };
        glm::vec3 PrimaryScatterRGB{ 0.02f, 0.14f, 0.18f };
        glm::mat4 PlanarReflectedViewProj{ 1.0f };

        RHI::RHITexture* FFTDisplacementTex = nullptr;
        RHI::RHITexture* FFTNormalJacobianTex = nullptr;
        RHI::RHITexture* WakeGridTex = nullptr;
        RHI::RHITexture* CausticsTex = nullptr;
        RHI::RHITexture* WaterReflectionTex = nullptr;
        RHI::RHITexture* WaterDepthTex = nullptr;
        RHI::RHITexture* PlanarColorTex = nullptr;

        RenderGraph::Resource FFTDisplacementRes = UINT32_MAX;
        RenderGraph::Resource FFTNormalJacobianRes = UINT32_MAX;
        RenderGraph::Resource WakeGridReadRes = UINT32_MAX;
        RenderGraph::Resource WakeGridWriteRes = UINT32_MAX;
        RenderGraph::Resource CausticsRes = UINT32_MAX;
        RenderGraph::Resource WaterReflectionRes = UINT32_MAX;
        RenderGraph::Resource WaterDepthRes = UINT32_MAX;
        RenderGraph::Resource PlanarColorRes = UINT32_MAX;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardWater>,
                  "BlackboardWater must remain trivially destructible");

    struct BlackboardTerrainClipmap {
        bool UseTerrainClipmap = false;
        bool UseAsyncDeform = false;
        bool ActiveAsyncCompute = false;
        bool UpdateVSMShadows = false;
        bool EnableRTProxy = false;
        bool HasDeformGridTex = false;

        uint32_t ClipmapCount = 0u;
        uint32_t ClipmapRings = 8u;
        uint32_t DeformResolution = 1024u;
        uint32_t ActiveStampCount = 0u;
        uint32_t DebugViewMode = 0u;
        float DeformGridMeters = 128.0f;
        float BaseCellMeters = 0.5f;
        float StagingRingUtilization = 0.0f;
        glm::vec2 DeformOriginXZ{ -64.0f, -64.0f };
        glm::vec2 PrevDeformOriginXZ{ -64.0f, -64.0f };

        RHI::RHITexture* DeformGridTex = nullptr;
        RenderGraph::Resource DeformGridReadRes = UINT32_MAX;
        RenderGraph::Resource DeformGridWriteRes = UINT32_MAX;
    };
    static_assert(std::is_trivially_destructible_v<BlackboardTerrainClipmap>,
                  "BlackboardTerrainClipmap must remain trivially destructible");

    struct BlackboardTransientPlan {
        static RHI::RHITextureUsage AliasedHDRUsage() noexcept {
            return RHI::RHITextureUsage::ShaderResource |
                   RHI::RHITextureUsage::ColorAttachment |
                   RHI::RHITextureUsage::Storage;
        }

        RenderTransientGraph* Graph = nullptr;
        RenderTransientBorrowScope* Scope = nullptr;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        uint32_t OutputWidth = 1u;
        uint32_t OutputHeight = 1u;
        RHI::RHITextureFormat SceneColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        RHI::RHITextureFormat DisplayColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        RHI::RHITextureFormat DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        bool UseHDRScreenStorage = false;
        bool AnyDeclared = false;

        RenderTransientGraph::Resource ResOpaqueColor = UINT32_MAX;
        RenderTransientGraph::Resource ResOpaqueDepth = UINT32_MAX;
        RenderTransientGraph::Resource ResStage1GeomNormal = UINT32_MAX;
        RenderTransientGraph::Resource ResStage1LayerMask = UINT32_MAX;
        RenderTransientGraph::Resource ResDBufferBaseColor = UINT32_MAX;
        RenderTransientGraph::Resource ResDBufferNormal = UINT32_MAX;
        RenderTransientGraph::Resource ResDBufferRoughMetal = UINT32_MAX;
        std::array<RenderTransientGraph::Resource, 4> ResVisGBuffers{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX
        };
        RenderTransientGraph::Resource ResVisBuffer64 = UINT32_MAX;
        RenderTransientGraph::Resource ResSSSTemp = UINT32_MAX;
        RenderTransientGraph::Resource ResScreenStorage = UINT32_MAX;
        RenderTransientGraph::Resource ResFXAA = UINT32_MAX;
        std::array<RenderTransientGraph::Resource, 4> ResSSRColors{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX
        };
        std::array<RenderTransientGraph::Resource, 6> ResBloomLevels{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX
        };
        RenderTransientGraph::Resource ResDOFColor = UINT32_MAX;
        RenderTransientGraph::Resource ResMotionBlurColor = UINT32_MAX;

        RenderTransientGraph::Resource AddTexture(std::string_view name,
                                                  RHI::RHITextureDesc desc,
                                                  bool allowAlias = true) {
            if (!Graph) return UINT32_MAX;
            const uint64_t bpp =
                (desc.Format == RHI::RHITextureFormat::RGBA16_FLOAT || desc.Format == RHI::RHITextureFormat::R64_UINT)
                    ? 8ull
                    : (desc.Format == RHI::RHITextureFormat::RGBA32_FLOAT ? 16ull : 4ull);
            const uint64_t estBytes =
                static_cast<uint64_t>((std::max)(desc.Width, 1u)) *
                static_cast<uint64_t>((std::max)(desc.Height, 1u)) * bpp;
            AnyDeclared = true;
            return Graph->AddResource({
                std::string(name),
                RenderTransientGraph::Kind::TransientTexture,
                std::move(desc),
                { estBytes, 1, 1, 0, false },
                false,
                allowAlias
            });
        }

        RenderTransientGraph::Resource AddBuffer(std::string_view name,
                                                 RHI::RHIBufferDesc desc,
                                                 uint64_t estimatedBytes,
                                                 bool allowAlias = true) {
            if (!Graph) return UINT32_MAX;
            AnyDeclared = true;
            return Graph->AddResource({
                std::string(name),
                RenderTransientGraph::Kind::TransientBuffer,
                std::move(desc),
                { estimatedBytes, 1, 1, 0, false },
                false,
                allowAlias
            });
        }
    };
    static_assert(std::is_trivially_destructible_v<BlackboardTransientPlan>,
                  "BlackboardTransientPlan must remain trivially destructible");

} // namespace Kite
