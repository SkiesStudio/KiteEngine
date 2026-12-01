#pragma once

#include <Kite/ScriptRegistry.hpp>
#include <Kite/Components.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/AssetMetadataSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/ContentBrowserPanel.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/ScriptCompiler.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/JobSystemEnkiTS.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/ParallelECS.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Package.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ShadowMap.hpp>
#include <Kite/Cubemap.hpp>
#include <Kite/Skybox.hpp>
#include <Kite/AudioEngine.hpp>
#include "../Fixtures/Assets/scripts/ThirdPersonController.hpp"
#include "../Fixtures/Assets/scripts/ThirdPersonCamera.hpp"
#include <glm/gtc/quaternion.hpp>
#include <KiteSpline/SplinePlugin.hpp>
#include <KiteSpline/Curve3D.hpp>
#include <KiteSpline/SplineComponent.hpp>
#include <KiteSpline/TrackGenerator.hpp>
#include <KiteSpline/SplineEditor.hpp>
#include <KiteSpline/SplineSerializer.hpp>
#include <KiteTerrain/TerrainPlugin.hpp>
#include <KiteTerrain/TerrainData.hpp>
#include <KiteTerrain/TerrainCollider.hpp>
#include <KiteTerrain/TerrainChunk.hpp>
#include <KiteTerrain/TerrainMesh.hpp>
#include <KiteTerrain/TerrainSculptor.hpp>
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <KiteTerrain/TerrainComponent.hpp>
#include <KiteTerrain/TerrainSerializer.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/BlendSpace1D.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/Animator.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshImporter.hpp>
#include <Kite/SkinningPipeline.hpp>
#include <Kite/SceneRenderer.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/VFXCommon.hpp>
#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/ParticleRenderer.hpp>
#include <Kite/CurlNoise.hpp>
#include <Kite/ParticleCollision.hpp>
#include <Kite/ParticleForceField.hpp>
#include <Kite/CharacterVFX.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXEditorPanel.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHISurface.hpp>
#include <Kite/RHI/RHISwapChain.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/RHIECSStreamer.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISwitcher.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/GLVFXCompatibilityAdapter.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/UI/UITypes.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <Kite/UI/UIFont.hpp>
#include <Kite/UI/UINode.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/Application.hpp>
#include <Kite/Window.hpp>
#include <imgui.h>
#include <ImGuizmo.h>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>
#ifdef _WIN32
#if defined(APIENTRY)
#undef APIENTRY
#endif
#include <d3d12.h>
#endif
#include <GLFW/glfw3.h>
#include <iostream>
#include <cstring>
#include <chrono>
#include <atomic>
#include <unordered_set>
#include <fstream>
#include <string>
#include <filesystem>
#include <cmath>
#include <cassert>
#include <glm/gtc/matrix_transform.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <crtdbg.h>
#endif

#include <Kite/RenderCommand.hpp>

// Ensure test assertions are active and evaluate expressions even in Release builds (where NDEBUG is defined):
#ifdef assert
#undef assert
#endif
#define assert(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "\n[TEST FAILED] Assertion failed: " << #expr << "\n  File: " << __FILE__ << "\n  Line: " << __LINE__ << std::endl; \
            std::abort(); \
        } \
    } while (0)

struct ScopedGLContext {
    std::unique_ptr<Kite::Window> Window;
    ScopedGLContext() {
        if (!Kite::Window::HasActiveContext()) {
            if (!Kite::Window::IsGLFWInitialized()) {
                glfwInit();
            }
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            Kite::WindowProps props;
            props.Title = "Kite Test GL Context";
            props.Width = 640;
            props.Height = 480;
            props.GraphicsBackend = Kite::GraphicsAPI::OpenGL;
            props.Maximized = false;
            Window = std::make_unique<Kite::Window>(props);
            Kite::RenderCommand::Init(reinterpret_cast<Kite::GLProcAddressFn>(glfwGetProcAddress));
        }
    }
    ~ScopedGLContext() {
        if (Window) {
            glfwMakeContextCurrent(nullptr);
            Window.reset();
        }
    }
};

// =============================================================================
// Test Mock Script for Testing Reflection & Serialization
// =============================================================================
class CarPlayerScript : public Kite::ScriptableEntity {
public:
    float ForwardTorque = 1500.0f;
    float MaxSteerAngle = 35.0f;
    float BrakeTorque = 2500.0f;
    bool EnableBoost = true;

    void OnCreate() override {}
    void OnUpdate(Kite::Timestep ts) override { (void)ts; }
    void OnDestroy() override {}

    KITE_SCRIPT_FIELDS(CarPlayerScript,
        KITE_FIELD(ForwardTorque, 100.0f, 10000.0f, "Engine drive torque in N.m"),
        KITE_FIELD(MaxSteerAngle, 10.0f, 60.0f, "Maximum steering angle in degrees"),
        KITE_FIELD(BrakeTorque, 100.0f, 10000.0f, "Braking force in N.m"),
        KITE_FIELD(EnableBoost, "Enable speed boost")
    )
};

KITE_REGISTER_SCRIPT(CarPlayerScript);

inline bool FloatEq(float a, float b, float eps = 1e-3f) {
    return std::abs(a - b) <= eps;
}

inline bool Vec3Eq(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
    return FloatEq(a.x, b.x, eps) && FloatEq(a.y, b.y, eps) && FloatEq(a.z, b.z, eps);
}

// =============================================================================
// Test Step Declarations (Steps 1 to 84)
// =============================================================================
// Milestone 1 (Steps 1-4)
bool RunTest_Step1_ScriptRegistry();
bool RunTest_Step2_HierarchyTraversal();
bool RunTest_Step3_FieldBuffersAndBinding();
bool RunTest_Step4_AssemblyRoundtrip();

// Milestone 2 (Steps 5-7)
bool RunTest_Step5_RelationshipAndTransform();
bool RunTest_Step6_Phase15_ArchetypePresets();
bool RunTest_Step7_Phase15_HierarchicalTreeView();

// Milestone 3 (Steps 8-13)
bool RunTest_Step8_Phase15_DragAndDropReparenting();
bool RunTest_Step9_Phase15_DeferredAndRecursiveLifecycle();
bool RunTest_Step10_Phase16_StructuredComponentWidgets();
bool RunTest_Step11_Phase16_CategorizedComponentPopup();
bool RunTest_Step12_Phase16_ScriptReflectionMacro();
bool RunTest_Step13_Phase16_DualContextPropertiesInspector();

// Milestone 4 (Steps 14-21)
bool RunTest_Step14_Phase17_AssetUUIDAndMetaPipeline();
bool RunTest_Step15_Phase17_RightClickAssetCreation();
bool RunTest_Step16_Phase17_DedicatedMaterialInspector();
bool RunTest_Step17_Phase18_DragDropPipelinesAndClassCreation();
bool RunTest_Step18_Phase18_SafeSceneStateSimulation();
bool RunTest_Step19_Phase18_DecoupledKiteScriptsModule();
bool RunTest_Step20_Phase18_AntiLockShadowCopyAndStatePreservation();
bool RunTest_Step21_Phase18_AsyncBackgroundScriptCompiler();

// Milestone 5 (Steps 22-26)
bool RunTest_Step22_Phase19_CoreJobSystemEngine();
bool RunTest_Step23_Phase19_JoltPhysicsBridgeEnkiTS();
bool RunTest_Step24_Phase19_ParallelECSProcessing();
bool RunTest_Step25_Phase20_ComponentPerWheelVehicle();
bool RunTest_Step26_CarTestSceneSimulate();

// Milestone 6 (Steps 27-32)
bool RunTest_Step27_Phase23_PackageAndVFS();
bool RunTest_Step28_Phase24_MaterialAndFlyweight();
bool RunTest_Step29_Phase25_SoftShadowsAndDynamicShadowMap();
bool RunTest_Step30_Phase26_HDRCubemapAndIBL();
bool RunTest_Step31_Phase27_CoreAudioSubsystem();
bool RunTest_Step32_Phase28_MultiPartVehicleRigging();

// Milestone 7 (Steps 33-41)
bool RunTest_Step33_Phase29A_SplineTrackPlugin();
bool RunTest_Step34_Phase29B_TerrainPlugin();
bool RunTest_Step35_SceneWithSplineAndTerrain();
bool RunTest_Step36_Phase30_Step1_CoreSkeletalDataStructures();
bool RunTest_Step37_Phase30_Step2_GPUSkinningAndShaderPipeline();
bool RunTest_Step38_Phase30_Step3_AnimationPoseEvaluatorAndBlendingTree();
bool RunTest_Step39_Phase30_Step4_KinematicCharacterController();
bool RunTest_Step40_Phase30_Step5_ECSIntegrationAndThirdPersonGameplayController();
bool RunTest_Step41_Phase30_Step6_CharacterSandboxPlaygroundAndSceneIntegration();

// Milestone 8 - Part 1: VFX & Particle Pipelines (Steps 42-47)
bool RunTest_Step42_Phase31_Step1_CoreVFXArchitectureAndParticlePool();
bool RunTest_Step43_Phase31_Step2_GPUInstancingAndBillboardingPipeline();
bool RunTest_Step44_Phase31_Step3_CurlNoisePhysicsCollisionsAndForceFields();
bool RunTest_Step45_Phase31_Step4_TextureSheetFlipbooksAndShadingPolish();
bool RunTest_Step46_Phase31_Step5_ECSIntegrationAndGameplayEventVFXEmitters();
bool RunTest_Step47_Phase31_Step6_VFXEditorPanelAndFinalVFXIntegration();

// Milestone 8 - Part 2: Modern NRI RHI Foundations (Steps 48-66)
bool RunTest_Step48_Phase32_Step1_NRICoreAndRHIDeviceLifecycle();
bool RunTest_Step49_Phase32_Step2_SwapchainAndFramesInFlight();
bool RunTest_Step50_Phase32_Step3_CrossAPIShaderCompiler();
bool RunTest_Step51_Phase32_Step4_PipelineLayoutAndPSOHashCache();
bool RunTest_Step52_Phase32_Step4_ExplicitBarrierManagement();
bool RunTest_Step53_Phase32_Step5_Part1_GPUMemoryAndBuffers();
bool RunTest_Step54_Phase32_Step5_Part2_DynamicStagingStreamer();
bool RunTest_Step55_Phase32_Step5_Part3_ECSStreamingAndIndirectDraw();
bool RunTest_Step61_Phase32_Step6_Part1_MultiBackendImGuiCore();
bool RunTest_Step62_Phase32_Step6_Part2_ViewportDescriptorBinding();
bool RunTest_Step63_Phase32_Step6_Part3_EngineRHISwitcherAndEditorWiring();
bool RunTest_Step64_Phase32_Step7_HeadlessRHIDeviceInitialization();
bool RunTest_Step65_Phase32_Step7_MultithreadedCommandRecording();
bool RunTest_Step66_Phase32_Step7_ValidationBarrierStateMachinePSOCacheSwapchain();

// Milestone 8 - Part 3: Viewport Multi-Pass PBR Scene Renderer (Steps 67-84)
bool RunTest_Step67_Phase33_Step1_CoreGeometryAndStreamer();
bool RunTest_Step68_Phase33_Step1_TransformStreamingAndRHISceneRenderer();
bool RunTest_Step69_Phase33_Step2_UnifiedHLSLShaderPipelineAndForwardPBR();
bool RunTest_Step70_Phase33_Step2_MetallicRoughnessPBRPipeline();
bool RunTest_Step71_Phase33_Step2_BindlessTexturesAndAnisotropicFiltering();
bool RunTest_Step72_Phase33_Step2_ForwardPlusMultiLightGPUBuffer();
bool RunTest_Step73_DirectionalCascadedShadowMapping();
bool RunTest_Step74_ImageBasedLightingAndEnvironmentMaps();
bool RunTest_Step75_ProceduralAtmosphericSkyboxPass();
bool RunTest_Step76_HDRRenderTargetAndResizeSync();
bool RunTest_Step77_ExposureAndToneMappingPass();
bool RunTest_Step78_AntiAliasingPass();
bool RunTest_Step79_GPUParticleVFXPass();
bool RunTest_Step80_RHIPhysicsDebugLinePipeline();
bool RunTest_Step81_PhysicsDebugSceneRendererIntegration();
bool RunTest_Step82_GPUObjectIDPicking();
bool RunTest_Step83_ViewportClickPickingIntegration();
bool RunTest_Step84_TripleBackendSwitchingAndVisualParity();

// Milestone 8 - Part 4: Phase 34 Declarative KiteUI In-Game UI & Hardware-Accelerated Canvas2D Subsystem (Steps 85+)
bool RunTest_Step85_Phase34_Step1_Part1_DecoupledKiteUI2DLibraryAndUITypes();
bool RunTest_Step86_Phase34_Step1_Part2_Canvas2DBatchingAndSDFPipeline();
bool RunTest_Step87_Phase34_Step2_MSDFFontAndTextLayout();
bool RunTest_Step88_Phase34_Step3_DOMTreeAnd2PassLayoutEngine();
bool RunTest_Step89_Phase34_Step4_DeclarativeUIParserAndHotReloading();
bool RunTest_Step90_Phase34_Step5_DataBindingAndHitTest();
bool RunTest_Step91_Phase34_Step6_RacingHUDFullIntegration();
bool RunTest_Step92_Phase34_Step7_RectTransform();
bool RunTest_Step93_Phase34_Step7_RectTransformGizmo();
bool RunTest_Step94_Phase34_Step7_Viewport2DModeAndGridSnapping();
bool RunTest_Step95_Phase34_Step7_UIPaletteAndDragDropSpawner();
bool RunTest_Step96_Phase34_Step7_BidirectionalDocumentSynchronization();
bool RunTest_Step97_Phase34_Step8_ScopedMVVMDataSourceAndInspectorUX();

// Milestone 9 - Part 1: Phase 35 High-Performance Vulkan 1.3 Graphics Backend & Editor Parity (Steps 98+)
bool RunTest_Step98_Phase35_Step4_VulkanGraphicsBackendAndParity();

// Milestone 9 - Part 2: Phase 36 Unified .kiteasset Architecture & Multi-Backend Component Resource Standardization (Steps 99+)
bool RunTest_Step99_Phase36_Step1_AssetDSLLexerAndParser();
bool RunTest_Step100_Phase37_RawMediaIngestionAndOptInDescriptors();


// Milestone 10 - Phase 38: Unity-Style Material Studio & RHI Forward Pipeline (Step 101)
bool RunTest_Step101_Phase38_MaterialSchemaInspectorAndHLSLStudio();

// Milestone 10 - Phase 39: Visual Particle & VFX Studio (Unity Shuriken Modules + Curves) (Step 102)
bool RunTest_Step102_Phase39_VisualParticleAndVFXStudio();

// Milestone 10 - Phase 38.1: Material Studio Parity & HLSL Compiler Suite (Step 104)
bool RunTest_Step104_Phase38_1_MaterialStudioParityAndHLSLCompiler();
bool RunTest_Step105_Phase38_2_DynamicReflectionAndAutomotiveShading();

bool RunTest_Step106_MaterialPipeline();
