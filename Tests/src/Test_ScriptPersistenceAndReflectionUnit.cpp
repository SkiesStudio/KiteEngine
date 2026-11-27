#include <Axle/Log.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptField.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/SceneCommandBuffer.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/AssemblySerializer.hpp>
#include <Axle/SimulationDriver.hpp>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

    std::atomic<int> g_FactoryCalls{ 0 };
    std::vector<std::string> g_ExecutionLog;

    class ReflectedSixTypeScript final : public Axle::ScriptableEntity {
    public:
        float Speed = 14.5f;
        int Lives = 3;
        bool ActiveFlag = true;
        glm::vec3 Offset{ 1.5f, -2.25f, 4.0f };
        std::string Title = "Axle Pilot \"Alpha\"";
        Axle::UUID TargetRef{ 424242ULL };

        AXLE_SCRIPT_FIELDS(ReflectedSixTypeScript,
            AXLE_FIELD_RANGE(Speed, 0.0f, 100.0f, "Movement speed"),
            AXLE_FIELD_RANGE(Lives, 1, 10, "Lives"),
            AXLE_FIELD(ActiveFlag, "Active flag"),
            AXLE_FIELD(Offset, "Offset vector"),
            AXLE_FIELD(Title, "Player title"),
            AXLE_FIELD_ENTITY(TargetRef, "Referenced entity")
        )
    };

    class OrderedScriptA final : public Axle::ScriptableEntity {
    public:
        std::string Label = "A";
        int UpdateCount = 0;
        int FixedCount = 0;
        int LateCount = 0;
        int EnableCount = 0;
        int DisableCount = 0;
        float LastUnscaledDt = 0.0f;
        float LastTimeScale = 1.0f;

        void OnCreate() override { g_ExecutionLog.push_back("Create:" + Label); }
        void OnEnable() override { ++EnableCount; g_ExecutionLog.push_back("Enable:" + Label); }
        void OnDisable() override { ++DisableCount; g_ExecutionLog.push_back("Disable:" + Label); }
        void OnDestroy() override { g_ExecutionLog.push_back("Destroy:" + Label); }
        void OnUpdate(Axle::Timestep) override { ++UpdateCount; g_ExecutionLog.push_back("Update:" + Label); }
        void OnFixedUpdate(Axle::Timestep) override { ++FixedCount; g_ExecutionLog.push_back("Fixed:" + Label); }
        void OnLateUpdate(Axle::Timestep) override {
            ++LateCount;
            LastUnscaledDt = GetUnscaledDeltaTime();
            LastTimeScale = GetTimeScale();
        }
    };

    class OrderedScriptB final : public Axle::ScriptableEntity {
    public:
        std::string Label = "B";
        OrderedScriptA* CachedSibling = nullptr;
        void OnCreate() override {
            CachedSibling = GetScript<OrderedScriptA>();
            g_ExecutionLog.push_back("Create:" + Label);
        }
        void OnEnable() override { g_ExecutionLog.push_back("Enable:" + Label); }
        void OnDisable() override { g_ExecutionLog.push_back("Disable:" + Label); }
        void OnDestroy() override { g_ExecutionLog.push_back("Destroy:" + Label); }
        void OnUpdate(Axle::Timestep) override { g_ExecutionLog.push_back("Update:" + Label); }
    };

    bool TestUBFreeReflectionAndZeroFactoryBind() {
        std::cout << "[RUN] TestUBFreeReflectionAndZeroFactoryBind..." << std::endl;
        g_FactoryCalls = 0;
        Axle::ScriptMetadata meta;
        meta.Name = "TrackedSixTypeScript";
        meta.Factory = []() -> Axle::ScriptableEntity* {
            ++g_FactoryCalls;
            return new ReflectedSixTypeScript();
        };
        meta.Destroyer = [](Axle::ScriptableEntity* inst) { delete inst; };

        Axle::ScriptFieldRegistry reg;
        ReflectedSixTypeScript::RegisterFields(reg);
        meta.Fields = reg.GetFields();
        Axle::ScriptRegistry::RegisterMetadata(meta.Name, meta, false);

        // Bind() must populate all 6 default values from static DefaultValue with ZERO Factory() calls
        Axle::ScriptSlot slot;
        slot.Bind("TrackedSixTypeScript");
        CHECK(g_FactoryCalls.load() == 0, "Bind() must NOT allocate via Factory()");
        CHECK(std::abs(slot.FloatFields.at("Speed") - 14.5f) < 1e-5f, "Static float default");
        CHECK(slot.IntFields.at("Lives") == 3, "Static int default");
        CHECK(slot.BoolFields.at("ActiveFlag") == true, "Static bool default");
        CHECK(slot.Vec3Fields.at("Offset") == glm::vec3(1.5f, -2.25f, 4.0f), "Static vec3 default");
        CHECK(slot.StringFields.at("Title") == "Axle Pilot \"Alpha\"", "Static string default");
        CHECK(slot.EntityFields.at("TargetRef") == Axle::UUID(424242ULL), "Static entity ref default");

        // Mutate buffers and verify accessor writes/reads directly on instance without offset UB
        slot.FloatFields["Speed"] = 88.0f;
        slot.IntFields["Lives"] = 7;
        slot.BoolFields["ActiveFlag"] = false;
        slot.Vec3Fields["Offset"] = glm::vec3(-5.0f, 3.0f, 9.0f);
        slot.StringFields["Title"] = "Ace Commander";
        slot.EntityFields["TargetRef"] = Axle::UUID(777888ULL);

        auto* inst = new ReflectedSixTypeScript();
        slot.Runtime = Axle::ScriptRuntimeHandle(inst, [](Axle::ScriptableEntity* p) { delete p; });
        slot.SyncFieldsToInstance();

        CHECK(std::abs(inst->Speed - 88.0f) < 1e-5f, "Accessor wrote Speed");
        CHECK(inst->Lives == 7, "Accessor wrote Lives");
        CHECK(inst->ActiveFlag == false, "Accessor wrote ActiveFlag");
        CHECK(inst->Offset == glm::vec3(-5.0f, 3.0f, 9.0f), "Accessor wrote Offset");
        CHECK(inst->Title == "Ace Commander", "Accessor wrote Title");
        CHECK(inst->TargetRef == Axle::UUID(777888ULL), "Accessor wrote EntityRef");

        inst->Title = "Updated In C++";
        inst->Lives = 9;
        slot.SyncFieldsFromInstance();
        CHECK(slot.StringFields.at("Title") == "Updated In C++", "Accessor read back string");
        CHECK(slot.IntFields.at("Lives") == 9, "Accessor read back int");

        slot.ResetFieldsToDefaults();
        CHECK(g_FactoryCalls.load() == 0, "ResetFieldsToDefaults() must not call Factory()");
        CHECK(std::abs(slot.FloatFields.at("Speed") - 14.5f) < 1e-5f, "Reset defaults restored float");
        slot.DestroyInstance();
        Axle::ScriptRegistry::UnregisterMetadata("TrackedSixTypeScript");
        std::cout << "[PASS] TestUBFreeReflectionAndZeroFactoryBind" << std::endl;
        return true;
    }

    bool TestMultiSlotOrderingEnableDisableAndTiming() {
        std::cout << "[RUN] TestMultiSlotOrderingEnableDisableAndTiming..." << std::endl;
        Axle::ScriptRegistry::Register<OrderedScriptA>("OrderedScriptA");
        Axle::ScriptRegistry::Register<OrderedScriptB>("OrderedScriptB");

        auto scene = std::make_shared<Axle::Scene>();
        auto entB = scene->CreateEntityWithUUID(Axle::UUID(200), "EntityB");
        auto entA = scene->CreateEntityWithUUID(Axle::UUID(100), "EntityA");

        // Intentional reverse insertion order; ExecutionOrder + UUID must order deterministically
        auto& stackB = entB.AddComponent<Axle::ScriptStackComponent>();
        const Axle::UUID lateId(999);
        stackB.AddScript<OrderedScriptB>("OrderedScriptB", 50, true).SlotID = lateId;

        auto& stackA = entA.AddComponent<Axle::ScriptStackComponent>();
        const Axle::UUID midId(20);
        const Axle::UUID firstId(10);
        stackA.AddScript<OrderedScriptA>("OrderedScriptA", 10, true).SlotID = midId;
        stackA.AddScript<OrderedScriptA>("OrderedScriptA", -5, true).SlotID = firstId;

        g_ExecutionLog.clear();
        scene->OnRuntimeStart();

        auto* instFirst = dynamic_cast<OrderedScriptA*>(stackA.FindSlot(firstId)->GetInstance());
        auto* instMid = dynamic_cast<OrderedScriptA*>(stackA.FindSlot(midId)->GetInstance());
        auto* instLate = dynamic_cast<OrderedScriptB*>(stackB.FindSlot(lateId)->GetInstance());
        CHECK(instFirst && instMid && instLate, "All multi-slot scripts instantiated");
        instFirst->Label = "First(-5)";
        instMid->Label = "Mid(10)";
        instLate->Label = "Late(50)";

        // Check sibling discovery on entity B if we add OrderedScriptA to entB too
        const Axle::UUID siblingAId = stackB.AddScript<OrderedScriptA>("OrderedScriptA", 60, true).SlotID;
        Axle::SimulationDriver driver(1.0f / 60.0f);
        driver.AdvanceFrame(1.0f / 60.0f, *scene);
        CHECK(stackB.FindSlot(siblingAId)->GetInstance() != nullptr, "Runtime added slot initializes via EnsureRuntimeSlotsInitialized");
        CHECK(instLate->CachedSibling == nullptr, "Before B's OnCreate sibling A did not exist yet");

        // Disable Mid(10) and advance a frame -> OnDisable fires, Update skipped
        g_ExecutionLog.clear();
        stackA.FindSlot(midId)->Enabled = false;
        driver.AdvanceFrame(1.0f / 60.0f, *scene);
        CHECK(instMid->DisableCount == 1, "Disabling slot triggers OnDisable");
        CHECK(instMid->UpdateCount == 1, "Disabled slot skipped OnUpdate");
        CHECK(instFirst->UpdateCount == 2, "Enabled slot ran OnUpdate");

        // Verify execution order: First(-5) before Late(50)
        auto posFirst = std::find(g_ExecutionLog.begin(), g_ExecutionLog.end(), "Update:First(-5)");
        auto posLate = std::find(g_ExecutionLog.begin(), g_ExecutionLog.end(), "Update:Late(50)");
        CHECK(posFirst != g_ExecutionLog.end() && posLate != g_ExecutionLog.end() && posFirst < posLate,
              "ExecutionOrder sorting strictly enforced");

        // Re-enable Mid(10) -> OnEnable fires again
        stackA.FindSlot(midId)->Enabled = true;
        driver.AdvanceFrame(1.0f / 60.0f, *scene);
        CHECK(instMid->EnableCount == 2, "Re-enabling slot triggers OnEnable");
        CHECK(instMid->UpdateCount == 2 && instMid->FixedCount == 2, "Re-enabled slot executes OnUpdate and OnFixedUpdate");

        // Paused timing seam: UnscaledDeltaTime > 0 while TimeScale == 0
        driver.Pause();
        driver.AdvanceFrame(0.025f, *scene);
        CHECK(std::abs(instFirst->LastUnscaledDt - 0.025f) < 1e-5f, "UnscaledDeltaTime stays live while paused");
        CHECK(instFirst->LastTimeScale == 0.0f, "TimeScale reports 0 while paused");

        // Verify sibling GetScript<T>() on entB now finds siblingA
        CHECK(entB.GetComponent<Axle::ScriptStackComponent>().GetScript<OrderedScriptA>() != nullptr,
              "GetScript finds typed slot on entity");
        CHECK(instLate->GetScript<OrderedScriptA>() != nullptr, "ScriptableEntity::GetScript resolves sibling slot");

        scene->OnRuntimeStop();
        CHECK(stackA.FindSlot(firstId)->GetInstance() == nullptr && stackA.FindSlot(midId)->GetInstance() == nullptr, "Stop clears all slots");

        Axle::ScriptRegistry::UnregisterMetadata("OrderedScriptA");
        Axle::ScriptRegistry::UnregisterMetadata("OrderedScriptB");
        std::cout << "[PASS] TestMultiSlotOrderingEnableDisableAndTiming" << std::endl;
        return true;
    }

    bool TestLateSpawnCreateAndPrefabCommandBuffer() {
        std::cout << "[RUN] TestLateSpawnCreateAndPrefabCommandBuffer..." << std::endl;
        Axle::ScriptRegistry::Register<OrderedScriptA>("OrderedScriptA");

        // Author a temporary prefab (.axle) with an entity carrying OrderedScriptA
        const auto tempDir = std::filesystem::temp_directory_path() / "AxleM17B1LateSpawn";
        std::filesystem::create_directories(tempDir);
        const auto prefabPath = tempDir / "LatePrefab.axle";
        {
            auto author = std::make_shared<Axle::Scene>();
            auto root = author->CreateEntity("PrefabRoot");
            root.AddComponent<Axle::ScriptStackComponent>("OrderedScriptA");
            CHECK(Axle::AssemblySerializer::Serialize(prefabPath, root, nullptr), "Write LatePrefab.axle");
        }

        struct SpawnerScript final : public Axle::ScriptableEntity {
            std::filesystem::path PrefabPath;
            Axle::Entity SpawnedCreated{};
            Axle::Entity SpawnedPrefab{};
            bool Spawned = false;
            void OnUpdate(Axle::Timestep) override {
                if (Spawned) return;
                Spawned = true;
                GetCommandBuffer().CreateEntity("LateEntity", [this](Axle::Entity ent) {
                    ent.AddComponent<Axle::ScriptStackComponent>("OrderedScriptA");
                    SpawnedCreated = ent;
                });
                GetCommandBuffer().InstantiatePrefab(PrefabPath, glm::vec3(1.0f, 2.0f, 3.0f), [this](Axle::Entity root) {
                    SpawnedPrefab = root;
                });
            }
        };

        Axle::ScriptRegistry::Register<SpawnerScript>("LateSpawnerScript");

        auto scene = std::make_shared<Axle::Scene>();
        auto spawner = scene->CreateEntity("Spawner");
        spawner.AddComponent<Axle::ScriptStackComponent>().AddScript<SpawnerScript>("LateSpawnerScript");

        Axle::SimulationDriver driver(1.0f / 60.0f);
        scene->OnRuntimeStart();
        auto* spawnerInst = spawner.GetComponent<Axle::ScriptStackComponent>().GetScript<SpawnerScript>();
        CHECK(spawnerInst != nullptr, "SpawnerScript created");
        spawnerInst->PrefabPath = prefabPath;

        // Tick 1: OnUpdate queues CreateEntity + InstantiatePrefab; FixedControls flushes both before OnFixedUpdate
        driver.AdvanceFrame(1.0f / 60.0f, *scene);
        CHECK(spawnerInst->SpawnedCreated && spawnerInst->SpawnedPrefab, "Deferred CreateEntity and InstantiatePrefab flushed");

        auto* instCreated = spawnerInst->SpawnedCreated.GetComponent<Axle::ScriptStackComponent>().GetScript<OrderedScriptA>();
        auto* instPrefab = spawnerInst->SpawnedPrefab.GetComponent<Axle::ScriptStackComponent>().GetScript<OrderedScriptA>();
        CHECK(instCreated != nullptr && instCreated->EnableCount == 1 && instCreated->UpdateCount == 0 &&
              instCreated->FixedCount == 1 && instCreated->LateCount == 1,
              "Late-spawned entity via CreateEntity initialized before OnFixedUpdate/OnLateUpdate");
        CHECK(instPrefab != nullptr && instPrefab->EnableCount == 1 && instPrefab->UpdateCount == 0 &&
              instPrefab->FixedCount == 1 && instPrefab->LateCount == 1,
              "Late-spawned entity via InstantiatePrefab initialized before OnFixedUpdate/OnLateUpdate");

        // Tick 2: Both late-spawned scripts execute OnUpdate + OnFixedUpdate + OnLateUpdate on the next frame
        const uint32_t tick2Count = driver.AdvanceFrame(1.0f / 60.0f, *scene);
        CHECK(tick2Count == 1 && instCreated->UpdateCount == 1 && instCreated->FixedCount == 2 && instCreated->LateCount == 2,
              "Late-spawned CreateEntity ticks normally on next frame");
        CHECK(instPrefab->UpdateCount == 1 && instPrefab->FixedCount == 2 && instPrefab->LateCount == 2,
              "Late-spawned InstantiatePrefab ticks normally on next frame");

        scene->OnRuntimeStop();
        Axle::ScriptRegistry::UnregisterMetadata("LateSpawnerScript");
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        Axle::ScriptRegistry::UnregisterMetadata("OrderedScriptA");
        std::cout << "[PASS] TestLateSpawnCreateAndPrefabCommandBuffer" << std::endl;
        return true;
    }

    bool TestPersistenceAndEntityRefRemapAcrossAllPaths() {
        std::cout << "[RUN] TestPersistenceAndEntityRefRemapAcrossAllPaths..." << std::endl;
        Axle::ScriptRegistry::Register<ReflectedSixTypeScript>("ReflectedSixTypeScript");

        auto scene = std::make_shared<Axle::Scene>();
        auto parent = scene->CreateEntity("ParentActor");
        auto child = scene->CreateEntity("ChildActor");
        auto external = scene->CreateEntity("ExternalActor");
        child.SetParent(parent, false);

        scene->GetUIDataContext().SetInt("Score", 500);
        scene->GetUIDataContext().RegisterAction("SecretAction", []() {}, parent.GetUUID());

        auto& pStack = parent.AddComponent<Axle::ScriptStackComponent>();
        Axle::UUID savedSlot0Id{ 0 };
        {
            auto& slot0 = pStack.AddScript("ReflectedSixTypeScript", -2, true);
            savedSlot0Id = slot0.SlotID;
            slot0.FloatFields["Speed"] = 33.25f;
            slot0.IntFields["Lives"] = 5;
            slot0.BoolFields["ActiveFlag"] = false;
            slot0.Vec3Fields["Offset"] = glm::vec3(7.0f, 8.0f, 9.0f);
            slot0.StringFields["Title"] = "Line with \"quotes\" and   spaces";
            slot0.EntityFields["TargetRef"] = child.GetUUID(); // Internal subtree ref -> MUST remap!
        }

        Axle::UUID savedSlot1Id{ 0 };
        {
            auto& slot1 = pStack.AddScript("ReflectedSixTypeScript", 15, false);
            savedSlot1Id = slot1.SlotID;
            slot1.EntityFields["TargetRef"] = external.GetUUID(); // External ref -> MUST stay external UUID!
        }

        // 1. SceneSerializer YAML Round-Trip (all 6 field types, SlotID, Enabled, ExecutionOrder)
        Axle::SceneSerializer writer(scene.get());
        const std::string yaml = writer.SerializeToString();
        auto loaded = std::make_shared<Axle::Scene>();
        Axle::SceneSerializer reader(loaded.get());
        CHECK(reader.DeserializeFromString(yaml), "SceneSerializer round-trip deserialize");

        auto loadedParent = loaded->GetEntityByUUID(parent.GetUUID());
        CHECK(loadedParent && loadedParent.HasComponent<Axle::ScriptStackComponent>(), "Restored ScriptStackComponent");
        const auto& lStack = loadedParent.GetComponent<Axle::ScriptStackComponent>();
        CHECK(lStack.Slots.size() == 2, "Restored both slots");
        CHECK(lStack.Slots[0].SlotID == savedSlot0Id && lStack.Slots[0].Enabled == true && lStack.Slots[0].ExecutionOrder == -2,
              "Restored slot 0 metadata");
        CHECK(std::abs(lStack.Slots[0].FloatFields.at("Speed") - 33.25f) < 1e-4f, "Restored float");
        CHECK(lStack.Slots[0].IntFields.at("Lives") == 5, "Restored int");
        CHECK(lStack.Slots[0].BoolFields.at("ActiveFlag") == false, "Restored bool");
        CHECK(lStack.Slots[0].Vec3Fields.at("Offset") == glm::vec3(7.0f, 8.0f, 9.0f), "Restored vec3");
        CHECK(lStack.Slots[0].StringFields.at("Title") == "Line with \"quotes\" and   spaces", "Restored string with quotes/spaces");
        CHECK(lStack.Slots[0].EntityFields.at("TargetRef") == child.GetUUID(), "Restored internal EntityRef");
        CHECK(lStack.Slots[1].SlotID == savedSlot1Id && lStack.Slots[1].Enabled == false && lStack.Slots[1].ExecutionOrder == 15,
              "Restored slot 1 metadata");
        CHECK(lStack.Slots[1].EntityFields.at("TargetRef") == external.GetUUID(), "Restored external EntityRef");

        // 2. DuplicateEntity EntityRef Remap (internal child ref remapped to cloned child, external unchanged)
        auto dupParent = scene->DuplicateEntity(parent);
        CHECK(dupParent && dupParent.HasComponent<Axle::ScriptStackComponent>(), "Duplicated parent has ScriptStack");
        auto dupChildren = dupParent.GetChildren();
        CHECK(dupChildren.size() == 1, "Duplicated child exists");
        const auto& dStack = dupParent.GetComponent<Axle::ScriptStackComponent>();
        CHECK(dStack.Slots[0].EntityFields.at("TargetRef") == dupChildren[0].GetUUID(),
              "DuplicateEntity remapped internal EntityRef to cloned child UUID");
        CHECK(dStack.Slots[0].EntityFields.at("TargetRef") != child.GetUUID(),
              "Cloned EntityRef is no longer original child UUID");
        CHECK(dStack.Slots[1].EntityFields.at("TargetRef") == external.GetUUID(),
              "DuplicateEntity preserved external EntityRef UUID");

        // 3. AssemblySerializer (.axle) Export + Import UUID Remap
        const auto tempDir = std::filesystem::temp_directory_path() / "AxleM17B1AssemblyRemap";
        std::filesystem::create_directories(tempDir);
        const auto asmPath = tempDir / "Subtree.axle";
        CHECK(Axle::AssemblySerializer::Serialize(asmPath, parent, nullptr), "Serialize Assembly");

        auto targetScene = std::make_shared<Axle::Scene>();
        auto instParent = targetScene->InstantiateAssembly(asmPath, nullptr);
        CHECK(instParent && instParent.HasComponent<Axle::ScriptStackComponent>(), "Instantiate Assembly");
        auto instChildren = instParent.GetChildren();
        CHECK(instChildren.size() == 1, "Instantiated Assembly child");
        const auto& aStack = instParent.GetComponent<Axle::ScriptStackComponent>();
        CHECK(aStack.Slots[0].EntityFields.at("TargetRef") == instChildren[0].GetUUID(),
              "AssemblySerializer remapped internal EntityRef to instantiated child UUID");
        CHECK(aStack.Slots[0].EntityFields.at("TargetRef") != child.GetUUID(),
              "Instantiated Assembly EntityRef differs from source child UUID");
        CHECK(aStack.Slots[0].StringFields.at("Title") == "Line with \"quotes\" and   spaces",
              "AssemblySerializer preserved string spaces/quotes");

        // 4. Scene::Copy Copy-Safe Handles + CopyValuesOnly (values preserved, action lambdas NOT copied)
        scene->OnRuntimeStart();
        CHECK(parent.GetComponent<Axle::ScriptStackComponent>().Slots[0].GetInstance() != nullptr, "Live runtime instance before Copy");
        auto copiedScene = Axle::Scene::Copy(scene);
        CHECK(copiedScene != nullptr, "Scene::Copy succeeded");
        auto copiedParent = copiedScene->GetEntityByUUID(parent.GetUUID());
        CHECK(copiedParent.GetComponent<Axle::ScriptStackComponent>().Slots[0].GetInstance() == nullptr,
              "Scene::Copy did NOT alias live ScriptRuntimeHandle");
        CHECK(copiedScene->GetUIDataContext().Get("Score") != nullptr &&
              std::get<int32_t>(*copiedScene->GetUIDataContext().Get("Score")) == 500,
              "Scene::Copy preserved UIDataContext values");
        CHECK(!copiedScene->GetUIDataContext().TriggerAction("SecretAction"),
              "Scene::Copy did NOT copy live action lambdas (CopyValuesOnly)");

        scene->OnRuntimeStop();
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        Axle::ScriptRegistry::UnregisterMetadata("ReflectedSixTypeScript");
        std::cout << "[PASS] TestPersistenceAndEntityRefRemapAcrossAllPaths" << std::endl;
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init(2);
    Axle::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestUBFreeReflectionAndZeroFactoryBind();
    ok = ok && TestMultiSlotOrderingEnableDisableAndTiming();
    ok = ok && TestLateSpawnCreateAndPrefabCommandBuffer();
    ok = ok && TestPersistenceAndEntityRefRemapAcrossAllPaths();

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    std::cout << "AxleScriptPersistenceAndReflectionTests: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
