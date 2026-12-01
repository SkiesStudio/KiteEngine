#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/SceneCommandBuffer.hpp>
#include <Kite/ParallelECS.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <iostream>
#include <thread>

struct EmptyTag {};
int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    int failures = 0;
    const auto check = [&](bool value) { if (!value) ++failures; };
    auto scene = std::make_shared<Kite::SceneData>();
    const std::string document = "Scene: Test\nEntities:\n  - Entity: 10\n    TransformComponent:\n      Translation: [ 1 , 2 , 3 ]\n    PhysicsPlugin:\n      Nested:\n        Value: 42\n        - Entity: 123\n";
    check(Kite::SceneDataDocument::Deserialize(document, *scene));
    auto entity = scene->GetEntityByUUID(Kite::UUID(10));
    check(entity.GetWorldTransform()[3].x == 1.0f);
    check(entity.GetScene() == nullptr);
    check(Kite::SceneDataDocument::Serialize(*scene).find("        Value: 42") != std::string::npos);
    check(scene->GetRegistry().view<Kite::IDComponent>().size() == 1);
    check(Kite::SceneDataDocument::Serialize(*scene).find("        - Entity: 123") != std::string::npos);
    auto copy = Kite::SceneData::Copy(scene);
    check(copy->GetPassiveSections(copy->GetEntityByUUID(Kite::UUID(10)))->size() == 1);
    Kite::SceneCommandBuffer oldCommands;
    oldCommands.DestroyEntity(entity);
    scene->Clear();
    auto replacement = scene->CreateEntity("Replacement");
    oldCommands.Execute(*scene);
    check(bool(replacement));
    check(!entity);
    check(oldCommands.GetLastRejectedCount() == 1);
    scene->GetCommandBuffer().DestroyEntity(replacement);
    std::thread worker([&] { scene->ExecuteCommandBuffer(); scene->DestroyEntity(replacement); });
    worker.join();
    check(bool(replacement));
    scene->ExecuteCommandBuffer();
    check(!replacement);
    auto root = scene->CreateEntity("Root");
    auto child = scene->CreateEntity("Child");
    child.SetParent(root, false);
    auto otherRoot = scene->CreateEntity("Other");
    otherRoot.GetComponent<Kite::HierarchyComponent>().Children = {child, child};
    scene->UpdateWorldTransformsParallel(1);
    check(otherRoot.GetComponent<Kite::HierarchyComponent>().Children.empty());
    root.AddComponent<EmptyTag>();
    child.AddComponent<EmptyTag>();
    std::atomic<int> count = 0;
    Kite::ParallelECS::ForEach<EmptyTag, const Kite::TransformComponent>(scene->GetRegistry(), [&](entt::entity, const Kite::TransformComponent&) { ++count; }, 1);
    check(count == 2);
    auto previous = root;
    for (int depth = 0; depth < 200; ++depth) {
        auto next = scene->CreateEntity();
        next.GetComponent<Kite::TransformComponent>().Translation.x = 1.0f;
        next.SetParent(previous, false);
        previous = next;
    }
    scene->UpdateWorldTransforms();
    check(previous.GetWorldTransform()[3].x == 200.0f);
    // Targeted recompute reaches deep ancestors without evaluating unrelated
    // trees on every authored reparent (large scene construction stays cheap).
    otherRoot.GetComponent<Kite::TransformComponent>().WorldMatrix[3].x = 123.0f;
    root.GetComponent<Kite::TransformComponent>().Translation.x = 5.0f;
    check(previous.RecomputeWorldTransform()[3].x == 205.0f);
    check(otherRoot.GetWorldTransform()[3].x == 123.0f);
    scene->UpdateWorldTransforms();
    check(previous.GetWorldTransform()[3].x == 205.0f);
    check(otherRoot.GetWorldTransform()[3].x == 0.0f);
    Kite::Entity expired;
    { Kite::SceneData temporary; expired = temporary.CreateEntity(); }
    check(!expired);
    scene.reset();
    copy.reset();
    Kite::JobSystem::Shutdown();
    std::cout << "SCENE_DATA_BOUNDARY failures=" << failures << '\n';
    return failures ? 1 : 0;
}
