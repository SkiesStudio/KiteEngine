#pragma once
#include <Kite/PluginServices.hpp>
#include "PluginSDKConfig.hpp"
#include <Kite/Scene.hpp>
#include <Kite/SceneExtension.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/WindField.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ExtensionDocument.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Project.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite::PluginServicesDetail {

using Registry = PluginRuntime::RegistrationRegistry;
inline constexpr const char* ExtensionKey = "kite.native.plugins";
inline const std::string& ExtensionKeyString() {
    static const std::string kKey(ExtensionKey);
    return kKey;
}

template<class F>
inline bool Checked(F&& operation) noexcept {
    try {
        return operation();
    } catch (...) {
        return false;
    }
}

struct CallbackScope {
    int& Depth;
    explicit CallbackScope(int& depth) : Depth(depth) { ++Depth; }
    ~CallbackScope() { --Depth; }
};

struct NativeType {
    std::shared_ptr<void> Code;
    SDK::ComponentType Hooks{};
    std::string Id;
    std::uint64_t Owner = 0;
    bool Active = true;
    bool OwnsUser = false;
    ~NativeType() {
        if (OwnsUser && Hooks.User && Hooks.DestroyUser) {
            Checked([&] { Hooks.DestroyUser(Hooks.User); return true; });
        }
    }
};

struct TypeBucket {
    std::shared_ptr<NativeType> Type;
    std::vector<void*> Instances;
    std::vector<SDK::EntityRef> Entities;
    std::vector<entt::entity> Handles;
    std::size_t ActiveCount = 0;
    std::unordered_map<entt::entity, std::uint32_t> EntityToSlot;
    ~TypeBucket() {
        while (!Instances.empty()) {
            const std::size_t idx = Instances.size() - 1;
            const bool wasStarted = idx < ActiveCount;
            void* data = Instances.back();
            const SDK::EntityRef ref = Entities.back();
            Instances.pop_back();
            Entities.pop_back();
            Handles.pop_back();
            if (wasStarted) --ActiveCount;
            if (wasStarted && Type && Type->Hooks.Stop) {
                Checked([&] { Type->Hooks.Stop(Type->Hooks.User, data, ref); return true; });
            }
            if (data && Type && Type->Hooks.Destroy) {
                Checked([&] { Type->Hooks.Destroy(Type->Hooks.User, data); return true; });
            }
        }
    }
};

struct StoredDebugLine {
    std::array<float, 3> From, To;
    std::array<float, 4> Color;
    std::uint16_t ChannelIndex = 0;
    bool DepthTest = true;
};

struct OwnerDebugBucket {
    std::shared_ptr<void> CodeLease;
    std::vector<std::string> Channels;
    std::vector<StoredDebugLine> Lines;
};

struct StoredProceduralProxy {
    std::uint64_t ProxyId = 0;
    std::uint64_t ContentRevision = 1;
    std::uint64_t EntityHandle = 0;
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    std::array<float, 4> RotationWxyz{1.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 3> Scale{1.0f, 1.0f, 1.0f};
    std::array<float, 3> LocalBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> LocalBoundsMax{0.0f, 0.0f, 0.0f};
    bool UseEntityTransform = false;
    bool Visible = true;
    bool CastsShadows = true;
    std::string MaterialPath;
    std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
    std::vector<ExtensionProceduralTextureBinding> TextureBindings;
    std::array<ExtensionProceduralLODLevel, 4> LODs;
    std::uint32_t LODCount = 0;
};

struct StoredProceduralTexture {
    std::uint64_t TextureId = 0;
    std::uint64_t ContentRevision = 1;
    std::uint64_t LastUpdateSeq = 0;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t ArrayLayers = 1;
    bool IsTextureArray = false;
    bool FromAssets = false;
    ExtensionProceduralTextureFormat Format = ExtensionProceduralTextureFormat::RGBA8_UNORM;
    bool SRGB = false;
    std::shared_ptr<std::vector<std::uint8_t>> MutablePixels;
    std::shared_ptr<const std::vector<std::uint8_t>> Pixels;
    std::vector<ExtensionProceduralTextureSubrect> RecentSubrects;
    std::vector<std::string> AssetPaths;
};

struct PendingTextureStagingSlice {
    std::uint64_t SliceHandle = 0;
    std::uint64_t TextureId = 0;
    std::uint32_t Layer = 0;
    std::uint32_t X = 0;
    std::uint32_t Y = 0;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t RowPitchBytes = 0;
    std::uint32_t BytesPerPixel = 0;
    std::shared_ptr<void> CodeLease;
    std::shared_ptr<std::vector<std::uint8_t>> Buffer;
};

struct StoredInstancedBatch {
    std::uint64_t BatchId = 0;
    std::uint64_t ContentRevision = 1;
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    ExtensionFoliageShadowPolicy ShadowPolicy = ExtensionFoliageShadowPolicy::Full;
    bool Visible = true;
    bool EnableNanite = true;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;
    std::string SpeciesId;
    std::string MaterialPath;
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{25.0f, 75.0f, 150.0f, 250.0f};
    std::uint32_t LODCount = 1;
    std::string ImpostorAlbedoPath;
    std::string ImpostorNormalPath;
    std::string ImpostorDepthPath;
    std::array<ExtensionProceduralLODLevel, 4> InlineLODs;
    std::uint32_t InlineLODCount = 0;
    std::shared_ptr<std::vector<ExtensionFoliageInstancePOD>> Instances;
    std::vector<std::uint64_t> VisibilityBitmask;
};

struct StoredFoliageBendStamp {
    std::uint64_t StampId = 0;
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    float Radius = 1.0f;
    std::array<float, 3> Velocity{0.0f, 0.0f, 0.0f};
    float Strength = 1.0f;
};

struct StoredVirtualGeometryTile {
    std::uint64_t TileId = 0;
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    std::uint64_t ContentRevision = 1;
    ExtensionVirtualGeometryTileMode Mode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
    std::uint32_t Flags = 0u;
    std::array<double, 3> WorldOriginD{0.0, 0.0, 0.0};
    std::array<float, 3> LocalBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> LocalBoundsMax{0.0f, 0.0f, 0.0f};
    std::int32_t QuantizeStepShift = -13;
    std::uint32_t GridWidth = 0;
    std::uint32_t GridDepth = 0;
    std::string MaterialPath;
    std::string CookedVPAGVfsPath;
    std::shared_ptr<const std::vector<std::uint8_t>> CookedVPAGBytes;
    std::shared_ptr<const std::vector<std::uint8_t>> CookedCDAGBytes;
    std::shared_ptr<const std::vector<ExtensionProceduralVertex>> InlineVertices;
    std::shared_ptr<const std::vector<std::uint32_t>> InlineIndices;
    std::shared_ptr<const std::vector<std::uint8_t>> LockedVertexMask;
    std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
    std::vector<ExtensionProceduralTextureBinding> TextureBindings;
};

struct StoredVirtualSplatPage {
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    std::uint64_t ContentRevision = 1;
    std::uint32_t PageResolution = 0;
    std::uint32_t Flags = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> Splat0RGBA;
    std::shared_ptr<const std::vector<std::uint8_t>> Splat1RGBA;
};

struct StoredWaterBody {
    std::uint64_t WaterId = 0;
    std::uint64_t EntityHandle = 0;
    std::uint64_t MeshProxyId = 0;
    std::uint64_t ContentRevision = 1;
    ExtensionWaterBodyKind Kind = ExtensionWaterBodyKind::Ocean;
    std::uint32_t Flags = 0u;
    std::array<double, 3> WorldOriginD{0.0, 0.0, 0.0};
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    float SwellAmplitude = 0.85f;
    float SwellWavelength = 42.0f;
    float SwellSteepness = 0.55f;
    float Choppiness = 0.65f;
    float WindCoupling = 1.0f;
    float WindDirectionDeg = 35.0f;
    std::uint32_t WaveOctaves = 6u;
    float ClipmapRadiusMeters = 32768.0f;
    float ClipmapBaseCellMeters = 0.15f;
    std::uint32_t ClipmapRingCount = 10u;
    float DepthMeters = 12.0f;
    float ShorelineWidth = 1.5f;
    float FlowSpeed = 0.0f;
    float FluidDensity = 1000.0f;
    std::array<float, 3> AbsorptionRGB{0.35f, 0.09f, 0.05f};
    std::array<float, 3> ScatterRGB{0.02f, 0.14f, 0.18f};
    float Turbidity = 0.18f;
    float SubsurfaceStrength = 0.65f;
    float IndexOfRefraction = 1.333f;
    float RefractionDistortion = 0.35f;
    float NormalStrength = 1.0f;
    float Roughness = 0.04f;
    float FoamDepthFadeMeters = 1.2f;
    float FoamCrestThreshold = 0.55f;
    float CausticsIntensity = 1.0f;
    float ShorelineWetnessHeight = 0.45f;
    std::string MaterialPath;
};

struct StoredWaterWakeStamp {
    std::uint64_t StampId = 0;
    std::array<double, 3> WorldPositionD{0.0, 0.0, 0.0};
    float RadiusMeters = 1.0f;
    std::array<float, 2> VelocityXZ{0.0f, 0.0f};
    float Strength = 1.0f;
    float TurbidityDeposit = 0.0f;
    std::uint32_t Flags = 0u;
};

struct StoredTerrainClipmap {
    std::uint64_t ClipmapId = 0;
    std::uint64_t EntityHandle = 0;
    std::uint64_t ContentRevision = 1;
    std::uint32_t Flags = 0u;
    std::uint32_t ClipmapRings = 8u;
    std::uint64_t HeightmapAtlasTexId = 0u;
    std::uint64_t Splat0AtlasTexId = 0u;
    std::uint64_t Splat1AtlasTexId = 0u;
    std::uint64_t HoleMaskTexId = 0u;
    std::uint64_t AlbedoArrayTexId = 0u;
    std::uint64_t NormalArrayTexId = 0u;
    std::uint64_t ORMArrayTexId = 0u;
    std::array<double, 3> WorldOriginD{0.0, 0.0, 0.0};
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    float SpacingMeters = 2.0f;
    float BaseCellMeters = 0.5f;
    float ClipmapRadiusMeters = 16384.0f;
    float ElevationMeters = 0.0f;
    float MinHeightMeters = -500.0f;
    float MaxHeightMeters = 2000.0f;
    std::uint32_t TileVertsPerSide = 129u;
    std::uint32_t AtlasGridTilesX = 1u;
    std::uint32_t AtlasGridTilesZ = 1u;
    std::uint32_t AtlasTexWidth = 1u;
    std::uint32_t AtlasTexHeight = 1u;
    float DeformGridMeters = 128.0f;
    std::uint32_t DeformResolution = 1024u;
    float CollisionDeformThreshold = 0.15f;
    float RTProxyRadiusMeters = 192.0f;
    std::uint32_t LayerCount = 1u;
    std::string MaterialPath;
    std::array<float, 8> LayerTiling{0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f};
    float POMHeightScale = 0.05f;
};

struct StoredTerrainDeformStamp {
    std::uint64_t StampId = 0;
    std::array<double, 3> WorldPositionD{0.0, 0.0, 0.0};
    std::array<double, 3> PrevWorldPositionD{0.0, 0.0, 0.0};
    float RadiusMeters = 2.0f;
    float DepthDeltaMeters = -0.8f;
    float RimHeightMeters = 0.2f;
    float ScorchOrMudFactor = 0.8f;
    ExtensionTerrainDeformKind Kind = ExtensionTerrainDeformKind::Crater;
    std::uint32_t Flags = 0u;
};

struct OwnerProceduralBucket {
    std::shared_ptr<void> CodeLease;
    std::unordered_map<std::uint64_t, StoredProceduralProxy> Proxies;
    std::unordered_map<std::uint64_t, StoredProceduralTexture> Textures;
    std::unordered_map<std::uint64_t, StoredInstancedBatch> InstancedBatches;
    std::vector<StoredFoliageBendStamp> BendStamps;
    std::unordered_map<std::uint64_t, StoredVirtualGeometryTile> VirtualGeometryTiles;
    std::unordered_map<std::uint64_t, StoredVirtualSplatPage> VirtualSplatPages;
    std::unordered_map<std::uint64_t, StoredWaterBody> WaterBodies;
    std::vector<StoredWaterWakeStamp> WaterWakeStamps;
    std::unordered_map<std::uint64_t, StoredTerrainClipmap> TerrainClipmaps;
    std::vector<StoredTerrainDeformStamp> TerrainDeformStamps;
    std::unordered_set<std::uint64_t> TriggeredDebrisHashes;
    std::deque<std::uint64_t> TriggeredDebrisOrder;
    std::uint64_t NextStagingSliceHandle = 1;
    std::unordered_map<std::uint64_t, PendingTextureStagingSlice> ActiveStagingSlices;
    std::vector<std::shared_ptr<std::vector<std::uint8_t>>> StagingRecyclePool;
};

// EnTT owns one host-compiled wrapper pool storing non-owning TypeBucket*
// pointers for O(k) per-entity access; PluginScene owns the SoA TypeBuckets.
struct NativeComponents { std::vector<TypeBucket*> Buckets; };

struct OwnerContext {
    std::shared_ptr<void> Code;
    OperationOwner Completions;
    std::atomic<bool> Active{true};
    bool Initialized = false;
};

struct PluginJob {
    std::shared_ptr<void> Code;
    JobHandle Handle;
    std::uint64_t Owner = 0, Scene = 0;
    bool Posted = false;
    std::atomic<bool> Succeeded{false};
    void (*Complete)(void*) = nullptr;
    void (*Destroy)(void*) = nullptr;
    void* Data = nullptr;
    ~PluginJob() { if (Destroy) Checked([&] { Destroy(Data); return true; }); }
};

struct PluginOwnedPhysicsBody {
    std::uint64_t SceneId = 0;
    PhysicsBodyHandle Handle{};
};

struct PluginBusInterfaceEntry {
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    const void* VTablePtr = nullptr;
    std::uint32_t StructSize = 0;
};

struct PluginBusSubscriptionEntry {
    std::uint64_t SubscriptionId = 0;
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    std::string Topic;
    SDK::PluginEventCallback Callback = nullptr;
    void* SubscriberUser = nullptr;
};

struct RegisteredViewportTool {
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    std::string ToolId;
    std::string DisplayName;
    SDK::ViewportToolCallbacksPOD Callbacks{};
    bool Active = true;
    ~RegisteredViewportTool() {
        Active = false;
        if (Callbacks.User && Callbacks.DestroyUser) {
            Checked([&] { Callbacks.DestroyUser(Callbacks.User); return true; });
        }
        Callbacks.User = nullptr;
        Callbacks.DestroyUser = nullptr;
        CodeLease.reset();
    }
};

struct RegisteredEditorPanel {
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    std::string PanelId;
    std::string Title;
    std::string ShortLabel;
    std::string IconName;
    std::string Tooltip;
    std::string LinkedViewportToolId;
    std::string TargetComponentTypeId;
    SDK::EditorPanelDescPOD Desc{};
    bool Open = false;
    mutable std::uint64_t LastTargetEntityUUID = 0;
    bool Active = true;
    ~RegisteredEditorPanel() {
        Active = false;
        if (Desc.User && Desc.DestroyUser) {
            Checked([&] { Desc.DestroyUser(Desc.User); return true; });
        }
        Desc.User = nullptr;
        Desc.DestroyUser = nullptr;
        CodeLease.reset();
    }
};

struct RegisteredEntityTemplate {
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    std::string TemplateId;
    std::string DisplayName;
    std::string Category;
    std::string IconName;
    std::string ComponentTypeId;
    std::string ActivatePanelId;
    std::array<float, 3> DefaultPosition{0.0f, 0.0f, 0.0f};
    std::int32_t SortOrder = 0;
    bool Active = true;
    ~RegisteredEntityTemplate() {
        Active = false;
        CodeLease.reset();
    }
};

struct RegisteredPluginIcon {
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    std::string IconName;
    std::string SvgContent;
    bool Active = true;
    ~RegisteredPluginIcon() {
        Active = false;
        CodeLease.reset();
    }
};

struct PluginUndoEntry {
    std::weak_ptr<PluginServiceSession::State> State;
    std::uint64_t Owner = 0;
    std::shared_ptr<void> CodeLease;
    void* Data = nullptr;
    bool (*Undo)(void*) = nullptr;
    bool (*Redo)(void*) = nullptr;
    void (*Destroy)(void*) = nullptr;
    bool Disarmed = false;

    void DisarmAndDestroy() {
        if (Disarmed) return;
        Disarmed = true;
        if (Destroy) {
            Checked([&] { Destroy(Data); return true; });
        }
        Data = nullptr;
        Undo = nullptr;
        Redo = nullptr;
        Destroy = nullptr;
        CodeLease.reset();
    }

    void AbandonWithoutDestroy() noexcept {
        Disarmed = true;
        Data = nullptr;
        Undo = nullptr;
        Redo = nullptr;
        Destroy = nullptr;
        CodeLease.reset();
    }

    ~PluginUndoEntry() { DisarmAndDestroy(); }
};

class PluginScene;

} // namespace Kite::PluginServicesDetail

namespace Kite {

struct PluginServiceSession::State : std::enable_shared_from_this<State> {
    std::shared_ptr<PluginServicesDetail::Registry::State> Registrations;
    const std::thread::id Thread = std::this_thread::get_id();
    std::atomic<bool> Alive{false};
    bool AcceptJobs = true;
    int CallbackDepth = 0;
    std::map<std::string, std::shared_ptr<PluginServicesDetail::NativeType>> Types;
    mutable std::shared_mutex OwnersMutex;
    std::map<std::uint64_t, std::shared_ptr<PluginServicesDetail::OwnerContext>> Owners;
    std::map<std::uint64_t, std::unique_ptr<PluginServicesDetail::PluginJob>> Jobs;
    std::uint64_t NextJob = 1;
    const SDK::EditorServices* EditorServices = nullptr;
    std::shared_ptr<void> EditorLifetime;
    SDK::SimulationScaleService SimScaleService{};
    SDK::PhysicsService PhysicsApi{};
    SDK::NavigationService NavApi{};
    SDK::EnvironmentService EnvironmentApi{};
    SDK::ProceduralGeometryService ProceduralApi{};
    SDK::AssetIOService AssetIOApi{};
    SDK::PluginBusService PluginBusApi{};
    SDK::WorldQueryService WorldQueryApi{};
    SDK::EditorViewportToolService ViewportToolApi{};
    EditorViewportToolHostCallbacks ViewportToolHost{};
    std::shared_ptr<void> ViewportToolHostLifetime;
    SDK::EditorPanelService EditorPanelApi{};
    EditorPanelHostCallbacks EditorPanelHost{};
    std::shared_ptr<void> EditorPanelHostLifetime;
    std::map<std::uint64_t, std::vector<std::uint64_t>> WeatherWindOverrideScenes;
    std::unordered_map<std::uint64_t, std::unordered_map<std::uint64_t, PluginServicesDetail::PluginOwnedPhysicsBody>> PluginPhysicsBodies;
    std::uint64_t NextPluginPhysicsBodyId = 1;
    std::unordered_map<std::string, PluginServicesDetail::PluginBusInterfaceEntry> PluginBusInterfaces;
    std::vector<PluginServicesDetail::PluginBusSubscriptionEntry> PluginBusSubscriptions;
    std::uint64_t NextPluginBusSubscriptionId = 1;
    std::unordered_map<std::uint64_t, SceneTransactionHistory*> SceneTransactionHistories;
    std::map<std::string, std::shared_ptr<PluginServicesDetail::RegisteredViewportTool>> ViewportTools;
    std::string ExplicitActiveViewportToolId;
    std::map<std::string, std::shared_ptr<PluginServicesDetail::RegisteredEditorPanel>> EditorPanels;
    std::map<std::string, std::shared_ptr<PluginServicesDetail::RegisteredEntityTemplate>> EntityTemplates;
    std::unordered_set<std::uint64_t> EntityTemplateCleanupOwners;
    std::map<std::string, std::shared_ptr<PluginServicesDetail::RegisteredPluginIcon>> PluginIcons;
    std::unordered_set<std::uint64_t> PluginIconCleanupOwners;
    std::string ActiveViewportModePanelId;
    bool ViewportModeSuspendedForPlay = false;
    std::uint64_t ActivePanelDrawingOwner = 0;
    std::unordered_map<std::uint64_t, std::vector<std::pair<std::uint64_t, PluginViewportOverlayLine>>> SceneViewportOverlayLines;
    std::unordered_map<std::uint64_t, std::vector<std::weak_ptr<PluginServicesDetail::PluginUndoEntry>>> OwnerUndoEntries;
    std::unordered_map<std::uint64_t, std::unordered_map<std::string, std::uint32_t>> OwnerMemoryGauges;
    std::vector<std::weak_ptr<SceneExtension>> Scenes;
    struct ActiveBatchContext {
        PluginServicesDetail::PluginScene* Scene = nullptr;
        const PluginServicesDetail::TypeBucket* Bucket = nullptr;
        const SDK::EntityRef* Entities = nullptr;
        std::uint32_t Count = 0u;
    } ActiveBatch{};

    bool Access(std::uint64_t owner) const {
        return Thread == std::this_thread::get_id() &&
               JobSystem::GetActiveTaskDepth() == 0 &&
               Alive &&
               PluginServicesDetail::Registry::OwnerIsActive(Registrations, owner);
    }

    bool AccessThreadSafe(std::uint64_t owner) const {
        if (Thread == std::this_thread::get_id() && JobSystem::GetActiveTaskDepth() == 0) {
            return Access(owner);
        }
        std::shared_lock<std::shared_mutex> lock(OwnersMutex);
        if (!Alive.load(std::memory_order_acquire)) return false;
        const auto found = Owners.find(owner);
        return found != Owners.end() && found->second &&
               found->second->Active.load(std::memory_order_acquire) &&
               found->second->Code != nullptr;
    }

    void StopOwner(std::uint64_t owner);

    std::shared_ptr<PluginServicesDetail::OwnerContext> EnsureOwner(std::uint64_t owner) {
        if (!Access(owner)) return {};
        const auto found = Owners.find(owner);
        if (found != Owners.end()) return found->second;
        auto context = std::make_shared<PluginServicesDetail::OwnerContext>();
        context->Code = PluginServicesDetail::Registry::LeaseFor(Registrations, owner);
        if (!context->Code) return {};
        struct Token { std::weak_ptr<State> Session; std::uint64_t Owner; };
        auto token = std::make_unique<Token>(Token{weak_from_this(), owner});
        const auto id = "kite.native.owner/" + std::to_string(owner);
        {
            std::unique_lock<std::shared_mutex> lock(OwnersMutex);
            Owners.emplace(owner, context);
        }
        bool registered = false;
        try {
            registered = PluginServicesDetail::Registry::RegisterFor(Registrations, owner, id.c_str(), token.get(), [](void* value) {
                std::unique_ptr<Token> tok(static_cast<Token*>(value));
                if (auto state = tok->Session.lock()) state->StopOwner(tok->Owner);
            });
        } catch (...) {
            std::unique_lock<std::shared_mutex> lock(OwnersMutex);
            Owners.erase(owner);
            throw;
        }
        if (!registered) {
            std::unique_lock<std::shared_mutex> lock(OwnersMutex);
            Owners.erase(owner);
            return {};
        }
        token.release();
        return context;
    }

    void Drain() {
        if (Thread != std::this_thread::get_id()) return;
        if (!Jobs.empty()) {
            std::vector<std::uint64_t> ready;
            for (auto& [id, job] : Jobs) if (!job->Posted && job->Handle.IsComplete()) ready.push_back(id);
            for (auto id : ready) {
                auto found = Jobs.find(id); if (found == Jobs.end()) continue;
                auto& job = *found->second;
                job.Handle.Wait(); job.Posted = true;
                auto context = Owners.find(job.Owner);
                if (context == Owners.end() || !Access(job.Owner)) { Jobs.erase(found); continue; }
                const auto posted = JobSystem::PostToMainThread(context->second->Completions.GetToken(), [weak = weak_from_this(), id] {
                    auto state = weak.lock(); if (!state) return;
                    const auto f = state->Jobs.find(id); if (f == state->Jobs.end()) return;
                    auto job = std::move(f->second); state->Jobs.erase(f);
                    if (state->Access(job->Owner) && job->Succeeded && SceneData::FindInstance(job->Scene) && job->Complete)
                        PluginServicesDetail::Checked([&] { job->Complete(job->Data); return true; });
                });
                if (posted != PostResult::Success) Jobs.erase(id);
            }
        }
        PluginRuntime::NativePlugin::CollectRetiredModules();
    }
};

} // namespace Kite

namespace Kite::PluginServicesDetail {

void UpdateTerrainClipmapTelemetry(const PluginServiceSession::State& state);

class PluginScene final : public SceneExtension {
public:
    SceneData& Scene;
    std::shared_ptr<PluginServiceSession::State> State;
    std::map<std::string, std::shared_ptr<NativeType>> TypePins;
    std::unordered_map<std::string, std::unique_ptr<TypeBucket>> Buckets;
    mutable std::vector<TypeBucket*> OrderedBuckets;
    mutable bool OrderDirty = true;
    std::unordered_map<std::uint64_t, OwnerDebugBucket> DebugBuckets;
    std::unordered_map<std::uint64_t, OwnerProceduralBucket> ProceduralBuckets;
    std::uint64_t NextProceduralProxyId = 1;
    std::uint64_t NextProceduralTextureId = 1;
    std::uint64_t NextInstancedBatchId = 1;
    std::uint64_t NextWaterBodyId = 1;
    std::uint64_t NextTerrainClipmapId = 1;
    bool Running = false, Faulted = false;
    unsigned Transactions = 0;

    PluginScene(SceneData& scene, std::shared_ptr<PluginServiceSession::State> state)
        : Scene(scene), State(std::move(state)) {}

    ~PluginScene() override {
        CallbackScope callback(State->CallbackDepth);
        Buckets.clear();
        OrderedBuckets.clear();
        DebugBuckets.clear();
        ProceduralBuckets.clear();
        if (State) UpdateTerrainClipmapTelemetry(*State);
    }

    SDK::EntityRef Ref(Entity entity) const {
        return {Scene.GetInstanceId(), static_cast<std::uint64_t>(entity.GetUUID())};
    }

    void EnsureOrderedBuckets() const {
        if (!OrderDirty) return;
        OrderedBuckets.clear();
        OrderedBuckets.reserve(Buckets.size());
        for (const auto& [id, bucket] : Buckets) {
            (void)id;
            if (bucket) OrderedBuckets.push_back(bucket.get());
        }
        std::sort(OrderedBuckets.begin(), OrderedBuckets.end(), [](const TypeBucket* a, const TypeBucket* b) {
            return std::tie(a->Type->Owner, a->Type->Id) < std::tie(b->Type->Owner, b->Type->Id);
        });
        OrderDirty = false;
    }

    void SwapSlots(TypeBucket& bucket, std::uint32_t a, std::uint32_t b) {
        if (a == b) return;
        std::swap(bucket.Instances[a], bucket.Instances[b]);
        std::swap(bucket.Entities[a], bucket.Entities[b]);
        std::swap(bucket.Handles[a], bucket.Handles[b]);
        bucket.EntityToSlot[bucket.Handles[a]] = a;
        bucket.EntityToSlot[bucket.Handles[b]] = b;
    }

    std::uint32_t AddSlot(TypeBucket& bucket, Entity entity, const SDK::EntityRef& ref, void* data) {
        const auto handle = static_cast<entt::entity>(entity);
        const auto slot = static_cast<std::uint32_t>(bucket.Instances.size());
        bucket.Instances.push_back(data);
        bucket.Entities.push_back(ref);
        bucket.Handles.push_back(handle);
        bucket.EntityToSlot.emplace(handle, slot);
        auto& nc = Scene.GetRegistry().get_or_emplace<NativeComponents>(entity);
        if (std::find(nc.Buckets.begin(), nc.Buckets.end(), &bucket) == nc.Buckets.end()) {
            nc.Buckets.push_back(&bucket);
        }
        return slot;
    }

    void StartSlot(TypeBucket& bucket, std::uint32_t slot) {
        if (slot < bucket.ActiveCount || !bucket.Type->Active || !State->Access(bucket.Type->Owner)) return;
        const auto activeIndex = static_cast<std::uint32_t>(bucket.ActiveCount);
        SwapSlots(bucket, slot, activeIndex);
        ++bucket.ActiveCount;
        if (bucket.Type->Hooks.Start && !Checked([&] {
                bucket.Type->Hooks.Start(bucket.Type->Hooks.User, bucket.Instances[activeIndex], bucket.Entities[activeIndex]);
                return true;
            })) {
            Faulted = true;
        }
    }

    bool RemoveSlot(TypeBucket& bucket, entt::entity handle, bool invokeStopAndDestroy) {
        const auto found = bucket.EntityToSlot.find(handle);
        if (found == bucket.EntityToSlot.end()) return false;
        const std::uint32_t slot = found->second;
        void* data = bucket.Instances[slot];
        const SDK::EntityRef ref = bucket.Entities[slot];
        const bool wasStarted = slot < bucket.ActiveCount;
        const std::size_t lastIdx = bucket.Instances.size() - 1;
        if (wasStarted) {
            const std::size_t lastActive = bucket.ActiveCount - 1;
            if (slot != lastActive) {
                SwapSlots(bucket, slot, static_cast<std::uint32_t>(lastActive));
            }
            --bucket.ActiveCount;
            if (lastActive != lastIdx) {
                SwapSlots(bucket, static_cast<std::uint32_t>(lastActive), static_cast<std::uint32_t>(lastIdx));
            }
        } else {
            if (slot != lastIdx) {
                SwapSlots(bucket, slot, static_cast<std::uint32_t>(lastIdx));
            }
        }
        bucket.Instances.pop_back();
        bucket.Entities.pop_back();
        bucket.Handles.pop_back();
        bucket.EntityToSlot.erase(handle);
        if (Scene.GetRegistry().valid(handle) && Scene.GetRegistry().all_of<NativeComponents>(handle)) {
            auto& nc = Scene.GetRegistry().get<NativeComponents>(handle);
            std::erase(nc.Buckets, &bucket);
        }
        if (invokeStopAndDestroy) {
            if (wasStarted && bucket.Type->Hooks.Stop) {
                Checked([&] { bucket.Type->Hooks.Stop(bucket.Type->Hooks.User, data, ref); return true; });
            }
            if (data) {
                Checked([&] { bucket.Type->Hooks.Destroy(bucket.Type->Hooks.User, data); return true; });
            }
        }
        return true;
    }

    std::pair<TypeBucket*, std::uint32_t> FindData(Entity entity, const std::string& id) const {
        if (!entity || !entity.HasComponent<NativeComponents>()) return {nullptr, 0u};
        const auto bIt = Buckets.find(id);
        if (bIt == Buckets.end() || !bIt->second) return {nullptr, 0u};
        const auto sIt = bIt->second->EntityToSlot.find(static_cast<entt::entity>(entity));
        if (sIt == bIt->second->EntityToSlot.end()) return {nullptr, 0u};
        return {bIt->second.get(), sIt->second};
    }

    bool Set(std::uint64_t owner, Entity entity, const std::string& id, const std::string& text) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate() || !entity) return false;
        const auto found = State->Types.find(id);
        if (found == State->Types.end() || found->second->Owner != owner || !found->second->Active) return false;
        const auto& type = found->second;
        const SDK::EntityRef ref = Ref(entity);
        void* createdData = nullptr;
        {
            CallbackScope callback(State->CallbackDepth);
            if (!Checked([&] {
                    createdData = type->Hooks.Create(type->Hooks.User, ref, text.data(), static_cast<std::uint32_t>(text.size()));
                    return createdData != nullptr;
                }) ||
                !State->Access(owner) || !type->Active || !entity) {
                if (createdData) {
                    Checked([&] { type->Hooks.Destroy(type->Hooks.User, createdData); return true; });
                }
                return false;
            }
        }
        TypePins.emplace(id, type);
        auto bIt = Buckets.find(id);
        if (bIt == Buckets.end()) {
            auto bucket = std::make_unique<TypeBucket>();
            bucket->Type = type;
            bIt = Buckets.emplace(id, std::move(bucket)).first;
            OrderDirty = true;
        }
        TypeBucket& bucket = *bIt->second;
        const auto handle = static_cast<entt::entity>(entity);
        if (bucket.EntityToSlot.contains(handle)) {
            CallbackScope callback(State->CallbackDepth);
            RemoveSlot(bucket, handle, /*invokeStopAndDestroy=*/true);
        }
        const std::uint32_t slot = AddSlot(bucket, entity, ref, createdData);
        if (Running && !Transactions) {
            CallbackScope callback(State->CallbackDepth);
            StartSlot(bucket, slot);
        }
        return true;
    }

    bool Remove(std::uint64_t owner, Entity entity, const std::string& id) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate()) return false;
        const auto [bucket, slot] = FindData(entity, id);
        (void)slot;
        if (!bucket || bucket->Type->Owner != owner) return false;
        CallbackScope callback(State->CallbackDepth);
        return RemoveSlot(*bucket, static_cast<entt::entity>(entity), /*invokeStopAndDestroy=*/true);
    }

    void Destroy(Entity entity) override {
        if (entity.HasComponent<NativeComponents>()) {
            CallbackScope callback(State->CallbackDepth);
            const auto bucketsCopy = entity.GetComponent<NativeComponents>().Buckets;
            const auto handle = static_cast<entt::entity>(entity);
            for (TypeBucket* bucket : bucketsCopy) {
                if (bucket) RemoveSlot(*bucket, handle, /*invokeStopAndDestroy=*/true);
            }
            if (Scene.GetRegistry().valid(handle) && Scene.GetRegistry().all_of<NativeComponents>(handle)) {
                Scene.GetRegistry().remove<NativeComponents>(entity);
            }
        }
    }

    void Clear() override {
        Running = false;
        DebugBuckets.clear();
        ProceduralBuckets.clear();
        CallbackScope callback(State->CallbackDepth);
        EnsureOrderedBuckets();
        for (auto it = OrderedBuckets.rbegin(); it != OrderedBuckets.rend(); ++it) {
            TypeBucket* bucket = *it;
            while (!bucket->Handles.empty()) {
                RemoveSlot(*bucket, bucket->Handles.back(), /*invokeStopAndDestroy=*/true);
            }
        }
        Buckets.clear();
        OrderedBuckets.clear();
        OrderDirty = true;
        Scene.GetRegistry().clear<NativeComponents>();
        Faulted = false;
        if (State) UpdateTerrainClipmapTelemetry(*State);
    }

    void ClearOwnerProcedural(std::uint64_t owner) {
        ProceduralBuckets.erase(owner);
        if (State) UpdateTerrainClipmapTelemetry(*State);
    }

    void RollbackOwner(std::uint64_t owner) {
        CallbackScope callback(State->CallbackDepth);
        std::erase_if(Buckets, [&](const auto& item) {
            TypeBucket* bucket = item.second.get();
            if (!bucket || bucket->Type->Owner != owner) return false;
            while (!bucket->Handles.empty()) {
                RemoveSlot(*bucket, bucket->Handles.back(), /*invokeStopAndDestroy=*/true);
            }
            return true;
        });
        OrderDirty = true;
        std::erase_if(TypePins, [&](const auto& item) { return item.second->Owner == owner; });
        DebugBuckets.erase(owner);
        ClearOwnerProcedural(owner);
    }

    bool CanCopy(Entity entity) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        for (const TypeBucket* bucket : entity.GetComponent<NativeComponents>().Buckets)
            if (!bucket || !bucket->Type->Active || !State->Access(bucket->Type->Owner)) return false;
        return true;
    }

    bool Copy(Entity destination, const SceneExtension& extension, Entity source,
              const std::unordered_map<std::uint64_t, std::uint64_t>& remap) override {
        const auto* other = dynamic_cast<const PluginScene*>(&extension);
        if (!other || !CanCopy(source) || !Scene.CanMutate()) return false;
        if (!source.HasComponent<NativeComponents>()) return true;
        std::vector<SDK::EntityRemap> mapping;
        mapping.reserve(remap.size());
        for (const auto& [from, to] : remap) mapping.push_back({from, to});
        const auto sourceBuckets = source.GetComponent<NativeComponents>().Buckets;
        const auto sourceHandle = static_cast<entt::entity>(source);
        const SDK::EntityRef destRef = Ref(destination);
        for (TypeBucket* srcBucket : sourceBuckets) {
            const auto slotIt = srcBucket->EntityToSlot.find(sourceHandle);
            if (slotIt == srcBucket->EntityToSlot.end()) continue;
            void* srcData = srcBucket->Instances[slotIt->second];
            const auto& type = srcBucket->Type;
            void* clonedData = nullptr;
            {
                CallbackScope callback(State->CallbackDepth);
                if (!Checked([&] {
                        clonedData = type->Hooks.Clone(type->Hooks.User, srcData, destRef, mapping.data(), static_cast<std::uint32_t>(mapping.size()));
                        return clonedData != nullptr;
                    }) ||
                    !type->Active || !State->Access(type->Owner) || !destination) {
                    if (clonedData) {
                        Checked([&] { type->Hooks.Destroy(type->Hooks.User, clonedData); return true; });
                    }
                    return false;
                }
            }
            TypePins.emplace(type->Id, type);
            auto dstIt = Buckets.find(type->Id);
            if (dstIt == Buckets.end()) {
                auto b = std::make_unique<TypeBucket>();
                b->Type = type;
                dstIt = Buckets.emplace(type->Id, std::move(b)).first;
                OrderDirty = true;
            }
            TypeBucket& dstBucket = *dstIt->second;
            const auto destHandle = static_cast<entt::entity>(destination);
            if (dstBucket.EntityToSlot.contains(destHandle)) {
                CallbackScope callback(State->CallbackDepth);
                RemoveSlot(dstBucket, destHandle, /*invokeStopAndDestroy=*/true);
            }
            const std::uint32_t slot = AddSlot(dstBucket, destination, destRef, clonedData);
            if (Running && !Transactions && type->Active && State->Access(type->Owner)) {
                CallbackScope callback(State->CallbackDepth);
                StartSlot(dstBucket, slot);
            }
        }
        return true;
    }

    bool Serialize(Entity entity, std::ostream& output) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        auto buckets = entity.GetComponent<NativeComponents>().Buckets;
        std::sort(buckets.begin(), buckets.end(), [](const TypeBucket* a, const TypeBucket* b) {
            return a->Type->Id < b->Type->Id;
        });
        const auto handle = static_cast<entt::entity>(entity);
        CallbackScope callback(State->CallbackDepth);
        for (const TypeBucket* bucket : buckets) {
            if (!bucket->Type->Active || !State->Access(bucket->Type->Owner)) return false;
            const auto slotIt = bucket->EntityToSlot.find(handle);
            if (slotIt == bucket->EntityToSlot.end()) continue;
            void* data = bucket->Instances[slotIt->second];
            ExtensionDocument document{bucket->Type->Id, bucket->Type->Hooks.Schema, bucket->Type->Hooks.Required, bucket->Type->Hooks.ContainsEntityReferences};
            if (!Checked([&] { return bucket->Type->Hooks.Serialize(bucket->Type->Hooks.User, data,
                [](void* sink, const char* bytes, std::uint32_t count) -> bool {
                    return Checked([&] { if (!bytes && count) return false; if (count) static_cast<std::string*>(sink)->append(bytes, count); return true; });
                }, &document.Payload); })) return false;
            WriteExtensionDocument(output, document);
        }
        return true;
    }

    bool Deserialize(Entity entity, const std::string& section, const std::vector<std::string>& lines) override {
        ExtensionDocument document;
        if (!ParseExtensionDocument(section, lines, document)) return false;
        const auto type = State->Types.find(document.TypeId);
        if (type == State->Types.end()) return false;
        const auto& hooks = type->second->Hooks;
        if (document.Schema != hooks.Schema || document.Required != hooks.Required || document.EntityReferences != hooks.ContainsEntityReferences) return false;
        return Set(type->second->Owner, entity, document.TypeId, document.Payload);
    }

    bool Ready(std::vector<std::string>& errors) const override {
        bool ready = !Faulted;
        for (const auto& [id, bucket] : Buckets) {
            (void)id;
            if (bucket && !bucket->Instances.empty() && (!bucket->Type->Active || !State->Access(bucket->Type->Owner))) ready = false;
        }
        for (auto entity : Scene.GetRegistry().view<PassiveExtensionComponent>())
            for (const auto& section : Scene.GetRegistry().get<PassiveExtensionComponent>(entity).Sections) {
                ExtensionDocument document;
                if (ParseExtensionDocument(section.SectionName, section.Lines, document) && State->Types.contains(document.TypeId)) ready = false;
            }
        if (!ready) errors.push_back("Native plugin data is inactive, incompatible or faulted");
        return ready;
    }

    void StartBucketTail(TypeBucket& bucket) {
        if (bucket.ActiveCount >= bucket.Instances.size() || !bucket.Type->Active || !State->Access(bucket.Type->Owner)) return;
        for (std::size_t i = bucket.ActiveCount; i < bucket.Instances.size(); ++i) {
            std::size_t minIdx = i;
            for (std::size_t j = i + 1; j < bucket.Instances.size(); ++j) {
                if (bucket.Entities[j].Entity < bucket.Entities[minIdx].Entity) minIdx = j;
            }
            if (minIdx != i) SwapSlots(bucket, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(minIdx));
        }
        while (bucket.ActiveCount < bucket.Instances.size()) {
            StartSlot(bucket, static_cast<std::uint32_t>(bucket.ActiveCount));
            if (Faulted) break;
        }
    }

    void Start() override {
        if (Running) return;
        Running = true;
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (TypeBucket* bucket : OrderedBuckets) {
            StartBucketTail(*bucket);
            if (Faulted) break;
        }
    }

    void Stop() override {
        Running = false;
        DebugBuckets.clear();
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (auto it = OrderedBuckets.rbegin(); it != OrderedBuckets.rend(); ++it) {
            TypeBucket* bucket = *it;
            while (bucket->ActiveCount > 0) {
                const std::size_t idx = --bucket->ActiveCount;
                if (bucket->Type->Hooks.Stop && !Checked([&] {
                        bucket->Type->Hooks.Stop(bucket->Type->Hooks.User, bucket->Instances[idx], bucket->Entities[idx]);
                        return true;
                    })) {
                    Faulted = true;
                }
            }
        }
    }

    void Update(ExtensionPhase phase, float dt) override {
        if (!Running || Faulted) return;
        if (phase == ExtensionPhase::Frame) {
            for (auto& [owner, bucket] : DebugBuckets) {
                (void)owner;
                bucket.Lines.clear();
            }
        }
        State->Drain();
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (TypeBucket* bucket : OrderedBuckets) {
            if (bucket->ActiveCount == 0 || !bucket->Type->Active || !State->Access(bucket->Type->Owner)) continue;
            const auto& hooks = bucket->Type->Hooks;
            void* const* instances = bucket->Instances.data();
            const SDK::EntityRef* entities = bucket->Entities.data();
            const std::size_t count = bucket->ActiveCount;
            if (hooks.UpdateBatch) {
                struct ActiveBatchGuard {
                    PluginServiceSession::State::ActiveBatchContext& Slot;
                    PluginServiceSession::State::ActiveBatchContext Saved;
                    ~ActiveBatchGuard() { Slot = Saved; }
                } batchGuard{State->ActiveBatch, State->ActiveBatch};
                State->ActiveBatch = {this, bucket, entities, static_cast<std::uint32_t>(count)};
                if (!Checked([&] {
                        hooks.UpdateBatch(hooks.User, instances, entities, static_cast<std::uint32_t>(count), static_cast<SDK::Phase>(phase), dt);
                        return true;
                    })) {
                    Faulted = true;
                    return;
                }
            } else if (hooks.Update) {
                for (std::size_t i = 0; i < count; ++i) {
                    if (!Checked([&] { hooks.Update(hooks.User, instances[i], entities[i], static_cast<SDK::Phase>(phase), dt); return true; })) {
                        Faulted = true;
                        return;
                    }
                }
            }
        }
    }

    std::uint16_t InternDebugChannel(OwnerDebugBucket& bucket, const char* channel) {
        const std::string_view sv = channel ? std::string_view(channel) : std::string_view{};
        for (std::size_t i = 0; i < bucket.Channels.size(); ++i) {
            if (bucket.Channels[i] == sv) return static_cast<std::uint16_t>(i);
        }
        bucket.Channels.emplace_back(sv);
        return static_cast<std::uint16_t>(bucket.Channels.size() - 1);
    }

    void ExtractDebug(std::vector<ExtensionDebugLine>& output) const override {
        for (const auto& [owner, bucket] : DebugBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& line : bucket.Lines) {
                ExtensionDebugLine out;
                out.CodeLease = bucket.CodeLease;
                out.From = line.From;
                out.To = line.To;
                out.Color = line.Color;
                if (line.ChannelIndex < bucket.Channels.size()) {
                    out.Channel = bucket.Channels[line.ChannelIndex];
                }
                out.DepthTest = line.DepthTest;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractProceduralMeshes(std::vector<ExtensionProceduralMesh>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [proxyId, p] : bucket.Proxies) {
                (void)proxyId;
                ExtensionProceduralMesh out;
                out.OwnerId = owner;
                out.ProxyId = p.ProxyId;
                out.ContentRevision = p.ContentRevision;
                out.CodeLease = bucket.CodeLease;
                out.EntityHandle = p.EntityHandle;
                out.Position = p.Position;
                out.RotationWxyz = p.RotationWxyz;
                out.Scale = p.Scale;
                out.LocalBoundsMin = p.LocalBoundsMin;
                out.LocalBoundsMax = p.LocalBoundsMax;
                out.UseEntityTransform = p.UseEntityTransform;
                out.Visible = p.Visible;
                out.CastsShadows = p.CastsShadows;
                out.MaterialPath = p.MaterialPath;
                out.ScalarOverrides = p.ScalarOverrides;
                out.TextureBindings = p.TextureBindings;
                out.LODs = p.LODs;
                out.LODCount = p.LODCount;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractProceduralTextures(std::vector<ExtensionProceduralTexture>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [texId, t] : bucket.Textures) {
                (void)texId;
                ExtensionProceduralTexture out;
                out.OwnerId = owner;
                out.TextureId = t.TextureId;
                out.ContentRevision = t.ContentRevision;
                out.LastUpdateSeq = t.LastUpdateSeq;
                out.CodeLease = bucket.CodeLease;
                out.Width = t.Width;
                out.Height = t.Height;
                out.ArrayLayers = t.ArrayLayers;
                out.IsTextureArray = t.IsTextureArray;
                out.FromAssets = t.FromAssets;
                out.Format = t.Format;
                out.SRGB = t.SRGB;
                out.Pixels = t.Pixels;
                out.PendingSubrects = t.RecentSubrects;
                out.AssetPaths = t.AssetPaths;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractInstancedBatches(std::vector<ExtensionInstancedBatch>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [batchId, b] : bucket.InstancedBatches) {
                (void)batchId;
                ExtensionInstancedBatch out;
                out.OwnerId = owner;
                out.BatchId = b.BatchId;
                out.ContentRevision = b.ContentRevision;
                out.CodeLease = bucket.CodeLease;
                out.BoundsMin = b.BoundsMin;
                out.BoundsMax = b.BoundsMax;
                out.ShadowPolicy = b.ShadowPolicy;
                out.Visible = b.Visible;
                out.EnableNanite = b.EnableNanite;
                out.CullDistance = b.CullDistance;
                out.ScaleToZeroStart = b.ScaleToZeroStart;
                out.DitherTransitionWidth = b.DitherTransitionWidth;
                out.SpeciesId = b.SpeciesId;
                out.MaterialPath = b.MaterialPath;
                out.MeshPaths = b.MeshPaths;
                out.LODDistances = b.LODDistances;
                out.LODCount = b.LODCount;
                out.ImpostorAlbedoPath = b.ImpostorAlbedoPath;
                out.ImpostorNormalPath = b.ImpostorNormalPath;
                out.ImpostorDepthPath = b.ImpostorDepthPath;
                out.InlineLODs = b.InlineLODs;
                out.InlineLODCount = b.InlineLODCount;
                out.Instances = b.Instances;
                out.VisibilityBitmask = b.VisibilityBitmask;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractFoliageBendStamps(std::vector<ExtensionFoliageBendStamp>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& st : bucket.BendStamps) {
                ExtensionFoliageBendStamp out;
                out.OwnerId = owner;
                out.StampId = st.StampId;
                out.CodeLease = bucket.CodeLease;
                out.Position = st.Position;
                out.Radius = st.Radius;
                out.Velocity = st.Velocity;
                out.Strength = st.Strength;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractVirtualGeometryTiles(std::vector<ExtensionVirtualGeometryTile>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [tileId, t] : bucket.VirtualGeometryTiles) {
                (void)tileId;
                ExtensionVirtualGeometryTile out;
                out.OwnerId = owner;
                out.TileId = t.TileId;
                out.TileX = t.TileX;
                out.TileZ = t.TileZ;
                out.ContentRevision = t.ContentRevision;
                out.CodeLease = bucket.CodeLease;
                out.Mode = t.Mode;
                out.Flags = t.Flags;
                out.WorldOriginD = t.WorldOriginD;
                out.LocalBoundsMin = t.LocalBoundsMin;
                out.LocalBoundsMax = t.LocalBoundsMax;
                out.QuantizeStepShift = t.QuantizeStepShift;
                out.GridWidth = t.GridWidth;
                out.GridDepth = t.GridDepth;
                out.MaterialPath = t.MaterialPath;
                out.CookedVPAGVfsPath = t.CookedVPAGVfsPath;
                out.CookedVPAGBytes = t.CookedVPAGBytes;
                out.CookedCDAGBytes = t.CookedCDAGBytes;
                out.InlineVertices = t.InlineVertices;
                out.InlineIndices = t.InlineIndices;
                out.LockedVertexMask = t.LockedVertexMask;
                out.ScalarOverrides = t.ScalarOverrides;
                out.TextureBindings = t.TextureBindings;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractVirtualSplatPages(std::vector<ExtensionVirtualSplatPage>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [key, p] : bucket.VirtualSplatPages) {
                (void)key;
                ExtensionVirtualSplatPage out;
                out.OwnerId = owner;
                out.TileX = p.TileX;
                out.TileZ = p.TileZ;
                out.ContentRevision = p.ContentRevision;
                out.PageResolution = p.PageResolution;
                out.Flags = p.Flags;
                out.CodeLease = bucket.CodeLease;
                out.Splat0RGBA = p.Splat0RGBA;
                out.Splat1RGBA = p.Splat1RGBA;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractWaterBodies(std::vector<ExtensionWaterBody>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [waterId, w] : bucket.WaterBodies) {
                (void)waterId;
                ExtensionWaterBody out;
                out.OwnerId = owner;
                out.WaterId = w.WaterId;
                out.EntityHandle = w.EntityHandle;
                out.MeshProxyId = w.MeshProxyId;
                out.ContentRevision = w.ContentRevision;
                out.CodeLease = bucket.CodeLease;
                out.Kind = w.Kind;
                out.Flags = w.Flags;
                out.WorldOriginD = w.WorldOriginD;
                out.BoundsMin = w.BoundsMin;
                out.BoundsMax = w.BoundsMax;
                out.SwellAmplitude = w.SwellAmplitude;
                out.SwellWavelength = w.SwellWavelength;
                out.SwellSteepness = w.SwellSteepness;
                out.Choppiness = w.Choppiness;
                out.WindCoupling = w.WindCoupling;
                out.WindDirectionDeg = w.WindDirectionDeg;
                out.WaveOctaves = w.WaveOctaves;
                out.ClipmapRadiusMeters = w.ClipmapRadiusMeters;
                out.ClipmapBaseCellMeters = w.ClipmapBaseCellMeters;
                out.ClipmapRingCount = w.ClipmapRingCount;
                out.DepthMeters = w.DepthMeters;
                out.ShorelineWidth = w.ShorelineWidth;
                out.FlowSpeed = w.FlowSpeed;
                out.FluidDensity = w.FluidDensity;
                out.AbsorptionRGB = w.AbsorptionRGB;
                out.ScatterRGB = w.ScatterRGB;
                out.Turbidity = w.Turbidity;
                out.SubsurfaceStrength = w.SubsurfaceStrength;
                out.IndexOfRefraction = w.IndexOfRefraction;
                out.RefractionDistortion = w.RefractionDistortion;
                out.NormalStrength = w.NormalStrength;
                out.Roughness = w.Roughness;
                out.FoamDepthFadeMeters = w.FoamDepthFadeMeters;
                out.FoamCrestThreshold = w.FoamCrestThreshold;
                out.CausticsIntensity = w.CausticsIntensity;
                out.ShorelineWetnessHeight = w.ShorelineWetnessHeight;
                out.MaterialPath = w.MaterialPath;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractWaterWakeStamps(std::vector<ExtensionWaterWakeStamp>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& st : bucket.WaterWakeStamps) {
                ExtensionWaterWakeStamp out;
                out.OwnerId = owner;
                out.StampId = st.StampId;
                out.CodeLease = bucket.CodeLease;
                out.WorldPositionD = st.WorldPositionD;
                out.RadiusMeters = st.RadiusMeters;
                out.VelocityXZ = st.VelocityXZ;
                out.Strength = st.Strength;
                out.TurbidityDeposit = st.TurbidityDeposit;
                out.Flags = st.Flags;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractTerrainClipmaps(std::vector<ExtensionTerrainClipmap>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& [clipId, tc] : bucket.TerrainClipmaps) {
                (void)clipId;
                ExtensionTerrainClipmap out;
                out.OwnerId = owner;
                out.ClipmapId = tc.ClipmapId;
                out.EntityHandle = tc.EntityHandle;
                out.ContentRevision = tc.ContentRevision;
                out.CodeLease = bucket.CodeLease;
                out.Flags = tc.Flags;
                out.ClipmapRings = tc.ClipmapRings;
                out.HeightmapAtlasTexId = tc.HeightmapAtlasTexId;
                out.Splat0AtlasTexId = tc.Splat0AtlasTexId;
                out.Splat1AtlasTexId = tc.Splat1AtlasTexId;
                out.HoleMaskTexId = tc.HoleMaskTexId;
                out.AlbedoArrayTexId = tc.AlbedoArrayTexId;
                out.NormalArrayTexId = tc.NormalArrayTexId;
                out.ORMArrayTexId = tc.ORMArrayTexId;
                out.WorldOriginD = tc.WorldOriginD;
                out.BoundsMin = tc.BoundsMin;
                out.BoundsMax = tc.BoundsMax;
                out.SpacingMeters = tc.SpacingMeters;
                out.BaseCellMeters = tc.BaseCellMeters;
                out.ClipmapRadiusMeters = tc.ClipmapRadiusMeters;
                out.ElevationMeters = tc.ElevationMeters;
                out.MinHeightMeters = tc.MinHeightMeters;
                out.MaxHeightMeters = tc.MaxHeightMeters;
                out.TileVertsPerSide = tc.TileVertsPerSide;
                out.AtlasGridTilesX = tc.AtlasGridTilesX;
                out.AtlasGridTilesZ = tc.AtlasGridTilesZ;
                out.AtlasTexWidth = tc.AtlasTexWidth;
                out.AtlasTexHeight = tc.AtlasTexHeight;
                out.DeformGridMeters = tc.DeformGridMeters;
                out.DeformResolution = tc.DeformResolution;
                out.CollisionDeformThreshold = tc.CollisionDeformThreshold;
                out.RTProxyRadiusMeters = tc.RTProxyRadiusMeters;
                out.LayerCount = tc.LayerCount;
                out.MaterialPath = tc.MaterialPath;
                out.LayerTiling = tc.LayerTiling;
                out.POMHeightScale = tc.POMHeightScale;
                output.push_back(std::move(out));
            }
        }
    }

    void ExtractTerrainDeformStamps(std::vector<ExtensionTerrainDeformStamp>& output) const override {
        for (const auto& [owner, bucket] : ProceduralBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& st : bucket.TerrainDeformStamps) {
                ExtensionTerrainDeformStamp out;
                out.OwnerId = owner;
                out.StampId = st.StampId;
                out.CodeLease = bucket.CodeLease;
                out.WorldPositionD = st.WorldPositionD;
                out.PrevWorldPositionD = st.PrevWorldPositionD;
                out.RadiusMeters = st.RadiusMeters;
                out.DepthDeltaMeters = st.DepthDeltaMeters;
                out.RimHeightMeters = st.RimHeightMeters;
                out.ScorchOrMudFactor = st.ScorchOrMudFactor;
                out.Kind = st.Kind;
                out.Flags = st.Flags;
                output.push_back(std::move(out));
            }
        }
    }

    void BeginTransaction() override { ++Transactions; }
    bool EndTransaction(bool commit) override {
        if (!Transactions) return false;
        --Transactions;
        if (commit && !Transactions && Running) {
            EnsureOrderedBuckets();
            CallbackScope callback(State->CallbackDepth);
            for (TypeBucket* bucket : OrderedBuckets) {
                StartBucketTail(*bucket);
                if (Faulted) break;
            }
        }
        return !Faulted;
    }
};

inline PluginServiceSession::State* Access(void* user, std::uint64_t owner) {
    auto* state = static_cast<PluginServiceSession::State*>(user);
    return state && state->Access(owner) ? state : nullptr;
}

inline PluginScene* FindPluginScene(PluginServiceSession::State& state, std::uint64_t sceneId) {
    SceneData* sd = SceneData::FindInstance(sceneId);
    if (!sd) return nullptr;
    auto ext = std::dynamic_pointer_cast<PluginScene>(sd->GetExtension(ExtensionKeyString()));
    if (!ext || ext->State.get() != &state) return nullptr;
    return ext.get();
}

inline bool IsFiniteFloat3(const float* p) {
    return p && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

inline bool IsFiniteQuat4(const float* q) {
    return q && std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2]) && std::isfinite(q[3]) &&
           (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) > 1e-8f;
}

void InitProceduralGeometryService(PluginServiceSession::State& state);
void InitProceduralGeometryService_Nanite(PluginServiceSession::State& state);
void InitProceduralGeometryService_Staging(PluginServiceSession::State& state);
void UpdateTerrainClipmapTelemetry(const PluginServiceSession::State& state);
void InitAssetIOService(PluginServiceSession::State& state);
void InitPhysicsServiceExtensions(PluginServiceSession::State& state);
void DestroyOwnerPluginPhysicsBodies(PluginServiceSession::State& state, std::uint64_t owner);
void InitNavigationServiceExtensions(PluginServiceSession::State& state);
void InitPluginBusService(PluginServiceSession::State& state);
void ClearOwnerPluginBus(PluginServiceSession::State& state, std::uint64_t owner);
void InitWorldQueryService(PluginServiceSession::State& state);
void InitEditorViewportToolService(PluginServiceSession::State& state);
void ClearOwnerEditorViewportTools(PluginServiceSession::State& state, std::uint64_t owner);
void InitEditorPanelService(PluginServiceSession::State& state);
void ClearOwnerEditorPanels(PluginServiceSession::State& state, std::uint64_t owner);
std::uint64_t ResolveEditorPanelTargetEntity(const PluginServiceSession::State& state,
                                             const PluginServicesDetail::RegisteredEditorPanel& panel,
                                             std::uint64_t sceneId,
                                             std::uint64_t selectedEntityUUID);

} // namespace Kite::PluginServicesDetail
