#pragma once

#include <Kite/Types.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/DataComponents.hpp>

#include <entt/entt.hpp>
#include <vector>
#include <unordered_set>
#include <functional>
#include <type_traits>
#include <mutex>

namespace Kite {

    /// High-performance multithreaded ECS utilities routing entt::registry batch operations
    /// into Kite::JobSystem worker threads with zero lock contention.
    class ParallelECS {
    public:
        using TransformChangeBuffers = std::vector<std::vector<entt::entity>>;
        // Helper to query size or size_hint across EnTT storage/multi-component views
        template<typename View>
        static size_t GetViewSizeHint(const View& view) {
            if constexpr (requires { view.size_hint(); }) {
                return static_cast<size_t>(view.size_hint());
            } else if constexpr (requires { view.size(); }) {
                return static_cast<size_t>(view.size());
            } else {
                return 0;
            }
        }

        // =====================================================================
        // PARALLEL VIEW ITERATION (ParallelFor on entt::view)
        // =====================================================================

        /// Iterates over all entities and components matching Components... across worker threads.
        /// Supports lambdas with signatures:
        ///   - func(entt::entity entity, Components&... comps, uint32_t threadIndex)
        ///   - func(entt::entity entity, Components&... comps)
        ///   - func(Components&... comps, uint32_t threadIndex)
        ///   - func(Components&... comps)
        ///   - func(entt::entity entity, uint32_t threadIndex)
        ///   - func(entt::entity entity)
        template<typename... Components, typename Func>
        static void ForEach(entt::registry& registry, Func&& func, uint32_t minBatchSize = 1024) {
            auto view = registry.view<Components...>();
            if (view.begin() == view.end()) return;

            const size_t estimatedCount = GetViewSizeHint(view);

            // Sequential fallback if JobSystem is not initialized or count is smaller than batch grain or single-threaded
            if (!JobSystem::IsInitialized() || estimatedCount < minBatchSize || JobSystem::GetTotalThreadCount() <= 1) {
                Detail::TaskExecutionScope iterationScope;
                for (auto entity : view) {
                    InvokeEntity<Components...>(view, entity, func, 0);
                }
                return;
            }

            // In EnTT, iterating `for (auto entity : view)` guarantees:
            // 1. Skips entt::tombstone (in_place_delete / stable storage)
            // 2. Checks view.contains(entity) across multi-component views
            // 3. Produces only valid, active entities in the view
            std::vector<entt::entity> entities;
            entities.reserve(estimatedCount);
            for (auto entity : view) {
                entities.push_back(entity);
            }

            if (entities.empty()) return;

            const uint32_t totalEntities = static_cast<uint32_t>(entities.size());
            JobSystem::ParallelForRange(totalEntities, [&view, &entities, &func](uint32_t start, uint32_t end, uint32_t threadNum) {
                for (uint32_t i = start; i < end; ++i) {
                    entt::entity entity = entities[i];
                    InvokeEntity<Components...>(view, entity, func, threadNum);
                }
            }, minBatchSize);
        }

        /// Iterates in parallel over a predetermined collection of entities, passing components and threadNum.
        template<typename... Components, typename Func>
        static void ForEachEntity(entt::registry& registry, const std::vector<entt::entity>& entities, Func&& func, uint32_t minBatchSize = 512) {
            if (entities.empty()) return;

            auto view = registry.view<Components...>();

            // Deduplicate and filter entities: must be valid in registry, not tombstone, and contained in view
            std::vector<entt::entity> validEntities;
            validEntities.reserve(entities.size());
            std::unordered_set<entt::entity> seen;
            seen.reserve(entities.size());

            for (entt::entity e : entities) {
                if (e != entt::null && e != entt::tombstone && registry.valid(e) && view.contains(e)) {
                    if (seen.insert(e).second) {
                        validEntities.push_back(e);
                    }
                }
            }

            const size_t count = validEntities.size();
            if (count == 0) return;

            if (!JobSystem::IsInitialized() || count < minBatchSize || JobSystem::GetTotalThreadCount() <= 1) {
                Detail::TaskExecutionScope iterationScope;
                for (size_t i = 0; i < count; ++i) {
                    InvokeEntity<Components...>(view, validEntities[i], func, 0);
                }
                return;
            }

            const uint32_t total = static_cast<uint32_t>(count);
            JobSystem::ParallelForRange(total, [&view, &validEntities, &func](uint32_t start, uint32_t end, uint32_t threadNum) {
                for (uint32_t i = start; i < end; ++i) {
                    InvokeEntity<Components...>(view, validEntities[i], func, threadNum);
                }
            }, minBatchSize);
        }

        // =====================================================================
        // PARALLEL TRANSFORM HIERARCHY EVALUATION
        // =====================================================================

        /// Evaluates local and world transforms in parallel without lock contention.
        /// Identifies root entities and distributes disjoint subtrees across worker threads.
        /// Returns true if any entity matrix or hierarchy link changed.
        static bool UpdateWorldTransforms(entt::registry& registry, uint32_t minBatchSize = 64,
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal = {},
            TransformChangeBuffers* changes = nullptr) {
            auto view = registry.view<TransformComponent>();
            if (view.begin() == view.end()) return false;

            bool anyHierarchy = false;
            bool hierarchyRepaired = false;

            // 1. Detect and repair cycles/self-parenting in hierarchy links
            for (auto entityID : view) {
                if (registry.all_of<HierarchyComponent>(entityID)) {
                    auto& hc = registry.get<HierarchyComponent>(entityID);
                    if (!hc.Children.empty()) anyHierarchy = true;
                    if (hc.Parent != entt::null) {
                        if (!registry.valid(hc.Parent) || !registry.all_of<TransformComponent>(hc.Parent) || hc.Parent == entityID) {
                            hc.Parent = entt::null;
                            hierarchyRepaired = true;
                        } else {
                            anyHierarchy = true;
                            // Cycle detection: walk up parent chain with Floyd's Tortoise-and-Hare algorithm
                            entt::entity slow = hc.Parent;
                            entt::entity fast = hc.Parent;
                            bool hasCycle = false;
                            while (fast != entt::null && registry.valid(fast) && registry.all_of<HierarchyComponent>(fast)) {
                                fast = registry.get<HierarchyComponent>(fast).Parent;
                                if (fast != entt::null && registry.valid(fast) && registry.all_of<HierarchyComponent>(fast)) {
                                    fast = registry.get<HierarchyComponent>(fast).Parent;
                                    slow = registry.get<HierarchyComponent>(slow).Parent;
                                    if (slow == fast || slow == entityID || fast == entityID) {
                                        hasCycle = true;
                                        break;
                                    }
                                }
                            }
                            if (hasCycle) {
                                hc.Parent = entt::null; // Break cycle
                                hierarchyRepaired = true;
                            }
                        }
                    }
                }
            }

            // Fast path for flat scenes (no active parent/child links): skip rebuilding Children vectors.
            if (!anyHierarchy) {
                thread_local std::vector<entt::entity> entities;
                entities.clear();
                entities.reserve(GetViewSizeHint(view));
                for (auto entityID : view) entities.push_back(entityID);
                const uint32_t count = static_cast<uint32_t>(entities.size());
                if (count == 0) return hierarchyRepaired;

                auto updateFlat = [&registry, &editLocal, changes](entt::entity entityID, uint32_t worker) -> bool {
                    if (editLocal) editLocal(entityID, glm::mat4(1.0f));
                    auto& transform = registry.get<TransformComponent>(entityID);
                    const glm::dvec3 localPosD = transform.GetLocalTranslationD();
                    if (transform.UseDoubleTranslation && transform.Translation != glm::vec3(transform.TranslationD)) {
                        transform.TranslationD = localPosD;
                        transform.UseDoubleTranslation = false;
                    } else if (!transform.UseDoubleTranslation) {
                        transform.TranslationD = localPosD;
                    }
                    const glm::mat4 nextLocal = transform.GetLocalTransform();
                    if (!(nextLocal == transform.LocalMatrix &&
                          nextLocal == transform.WorldMatrix &&
                          localPosD == transform.WorldTranslationD)) {
                        transform.LocalMatrix = nextLocal;
                        transform.WorldMatrix = nextLocal;
                        transform.WorldTranslationD = localPosD;
                        ++transform.TransformEpoch;
                        if (changes) (*changes)[worker].push_back(entityID);
                        return true;
                    }
                    return false;
                };

                if (editLocal || !JobSystem::IsInitialized() || count < minBatchSize || JobSystem::GetTotalThreadCount() <= 1) {
                    bool changed = hierarchyRepaired;
                    for (uint32_t i = 0; i < count; ++i) {
                        if (updateFlat(entities[i], 0)) changed = true;
                    }
                    return changed;
                }

                std::atomic<bool> anyChanged{hierarchyRepaired};
                const entt::entity* entityData = entities.data();
                JobSystem::ParallelForRange(count, [entityData, &updateFlat, &anyChanged](uint32_t start, uint32_t end, uint32_t worker) {
                    bool localChanged = false;
                    for (uint32_t i = start; i < end; ++i) {
                        if (updateFlat(entityData[i], worker)) localChanged = true;
                    }
                    if (localChanged) anyChanged.store(true, std::memory_order_relaxed);
                }, minBatchSize);
                return anyChanged.load(std::memory_order_relaxed);
            }

            // Parent is authoritative. Rebuild inverse links before partitioning;
            // stale/duplicate child lists must never make two jobs write one node.
            for (auto entityID : view) {
                if (registry.all_of<HierarchyComponent>(entityID)) registry.get<HierarchyComponent>(entityID).Children.clear();
            }
            for (auto entityID : view) {
                if (!registry.all_of<HierarchyComponent>(entityID)) continue;
                auto parent = registry.get<HierarchyComponent>(entityID).Parent;
                if (parent != entt::null) {
                    if (!registry.all_of<HierarchyComponent>(parent)) registry.emplace<HierarchyComponent>(parent);
                    registry.get<HierarchyComponent>(parent).Children.push_back(entityID);
                }
            }

            // 2. Collect all root entities (entities without active parents)
            thread_local std::vector<entt::entity> rootEntities;
            rootEntities.clear();
            rootEntities.reserve(GetViewSizeHint(view));

            for (auto entityID : view) {
                bool isRoot = true;
                if (registry.all_of<HierarchyComponent>(entityID)) {
                    const auto& hc = registry.get<HierarchyComponent>(entityID);
                    if (hc.Parent != entt::null && registry.valid(hc.Parent)) {
                        isRoot = false;
                    }
                }
                if (isRoot) {
                    rootEntities.push_back(entityID);
                }
            }

            const uint32_t rootCount = static_cast<uint32_t>(rootEntities.size());
            if (rootCount == 0) return hierarchyRepaired;

            // 3. Sequential fallback if small, single thread, or JobSystem uninitialized
            if (editLocal || !JobSystem::IsInitialized() || rootCount < minBatchSize || JobSystem::GetTotalThreadCount() <= 1) {
                bool changed = hierarchyRepaired;
                for (uint32_t i = 0; i < rootCount; ++i) {
                    if (UpdateEntitySubtree(registry, rootEntities[i], glm::mat4(1.0f), glm::dvec3(0.0), editLocal,
                        nullptr, changes ? &(*changes)[0] : nullptr)) changed = true;
                }
                return changed;
            }

            // 4. Parallel evaluation: Each thread processes its slice of root subtrees (disjoint memory)
            std::atomic<bool> anyChanged{hierarchyRepaired};
            const entt::entity* rootData = rootEntities.data();
            JobSystem::ParallelForRange(rootCount, [&registry, rootData, &anyChanged, changes](uint32_t start, uint32_t end, uint32_t threadNum) {
                bool localChanged = false;
                for (uint32_t i = start; i < end; ++i) {
                    if (UpdateEntitySubtree(registry, rootData[i], glm::mat4(1.0f), glm::dvec3(0.0), {},
                        nullptr, changes ? &(*changes)[threadNum] : nullptr)) localChanged = true;
                }
                if (localChanged) anyChanged.store(true, std::memory_order_relaxed);
            }, minBatchSize);
            return anyChanged.load(std::memory_order_relaxed);
        }

        // The owner validates/rebuilds hierarchy links at structural boundaries.
        static bool UpdateDirtyWorldTransforms(entt::registry& registry, const entt::sparse_set& dirty,
            uint32_t minBatchSize, uint64_t& visited,
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal = {},
            TransformChangeBuffers* changes = nullptr) {
            struct DirtyRootEntry {
                entt::entity Entity;
                glm::mat4 Inherited;
                glm::dvec3 InheritedPosD;
            };
            thread_local std::vector<DirtyRootEntry> roots;
            roots.clear();
            roots.reserve(dirty.size());
            for (const auto entity : dirty) {
                if (!registry.valid(entity) || !registry.all_of<TransformComponent>(entity)) continue;
                const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
                auto parent = hierarchy ? hierarchy->Parent : entt::null;
                const auto immediateParent = parent;
                while (parent != entt::null && !dirty.contains(parent)) {
                    const auto* ancestor = registry.try_get<HierarchyComponent>(parent);
                    parent = ancestor ? ancestor->Parent : entt::null;
                }
                if (parent != entt::null) continue;
                const auto* transform = registry.try_get<TransformComponent>(immediateParent);
                const glm::mat4 inherited = transform
                    ? InheritedParentTransform(transform->WorldMatrix, *hierarchy) : glm::mat4(1.0f);
                const glm::dvec3 inheritedPosD = (transform && hierarchy && hierarchy->InheritTransform)
                    ? transform->WorldTranslationD : glm::dvec3(0.0);
                roots.push_back({ entity, inherited, inheritedPosD });
            }

            const auto count = static_cast<uint32_t>(roots.size());
            if (count == 0) return false;
            if (editLocal || !JobSystem::IsInitialized() || count < minBatchSize || JobSystem::GetTotalThreadCount() <= 1) {
                bool changed = false;
                for (const auto& r : roots) {
                    changed |= UpdateEntitySubtree(registry, r.Entity, r.Inherited, r.InheritedPosD, editLocal, &visited,
                        changes ? &(*changes)[0] : nullptr);
                }
                return changed;
            }
            const auto* work = roots.data();
            std::atomic<bool> changed{false};
            std::atomic<uint64_t> nodeCount{0};
            JobSystem::ParallelForRange(count, [&](uint32_t start, uint32_t end, uint32_t threadNum) {
                uint64_t localVisited = 0;
                bool localChanged = false;
                for (auto i = start; i < end; ++i) {
                    const auto& r = work[i];
                    localChanged |= UpdateEntitySubtree(registry, r.Entity, r.Inherited, r.InheritedPosD, {}, &localVisited,
                        changes ? &(*changes)[threadNum] : nullptr);
                }
                nodeCount.fetch_add(localVisited, std::memory_order_relaxed);
                if (localChanged) changed.store(true, std::memory_order_relaxed);
            }, minBatchSize);
            visited += nodeCount.load(std::memory_order_relaxed);
            return changed.load(std::memory_order_relaxed);
        }

        // =====================================================================
        // PARALLEL COMMAND BUFFER (Thread-Safe Structural Mutations)
        // =====================================================================

        /// Command buffer allowing worker threads to record deferred entity/component mutations
        /// during parallel iterations and commit them on the main thread in a single batch.
        class CommandBuffer {
        public:
            void DestroyEntity(entt::entity entity) {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back([entity](entt::registry& reg) {
                    if (reg.valid(entity)) {
                        reg.destroy(entity);
                    }
                });
            }

            template<typename Component, typename... Args>
            void EmplaceOrReplace(entt::entity entity, Args&&... args) {
                // Capture arguments into deferred lambda
                auto tupleArgs = std::make_tuple(std::forward<Args>(args)...);
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back([entity, tupleArgs = std::move(tupleArgs)](entt::registry& reg) mutable {
                    if (reg.valid(entity)) {
                        std::apply([&reg, entity](auto&&... unpacked) {
                            reg.template emplace_or_replace<Component>(entity, std::forward<decltype(unpacked)>(unpacked)...);
                        }, std::move(tupleArgs));
                    }
                });
            }

            template<typename Component>
            void Remove(entt::entity entity) {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back([entity](entt::registry& reg) {
                    if (reg.valid(entity)) {
                        reg.template remove<Component>(entity);
                    }
                });
            }

            void Custom(std::function<void(entt::registry&)> command) {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back(std::move(command));
            }

            void Execute(entt::registry& registry) {
                std::vector<std::function<void(entt::registry&)>> toExecute;
                {
                    std::lock_guard<std::mutex> lock(m_Mutex);
                    toExecute.swap(m_Commands);
                }
                for (auto& cmd : toExecute) {
                    cmd(registry);
                }
            }

            size_t GetPendingCount() const {
                std::lock_guard<std::mutex> lock(m_Mutex);
                return m_Commands.size();
            }

            void Clear() {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.clear();
            }

        private:
            mutable std::mutex m_Mutex;
            std::vector<std::function<void(entt::registry&)>> m_Commands;
        };

    private:
        template<typename...>
        struct always_false : std::false_type {};

        static bool UpdateEntitySubtree(entt::registry& registry, entt::entity entityID,
            const glm::mat4& parentWorld, const glm::dvec3& parentWorldPosD,
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal = {}, uint64_t* visited = nullptr,
            std::vector<entt::entity>* changes = nullptr) {
            struct PendingNode {
                entt::entity Entity;
                glm::mat4 ParentWorld;
                glm::dvec3 ParentWorldPosD;
            };
            bool anyChanged = false;
            thread_local std::vector<PendingNode> pending;
            pending.clear();
            pending.push_back({ entityID, parentWorld, parentWorldPosD });
            while (!pending.empty()) {
                auto [current, parent, pPosD] = pending.back();
                pending.pop_back();
                if (!registry.valid(current) || !registry.all_of<TransformComponent>(current)) continue;
                if (visited) ++*visited;
                if (editLocal) editLocal(current, parent);
                auto& transform = registry.get<TransformComponent>(current);
                const glm::dvec3 localPosD = transform.GetLocalTranslationD();
                if (transform.UseDoubleTranslation && transform.Translation != glm::vec3(transform.TranslationD)) {
                    transform.TranslationD = localPosD;
                    transform.UseDoubleTranslation = false;
                } else if (!transform.UseDoubleTranslation) {
                    transform.TranslationD = localPosD;
                }
                const glm::mat4 nextLocal = transform.GetLocalTransform();
                glm::mat4 nextWorld = parent * nextLocal;
                const glm::dvec3 nextWorldPosD = pPosD + glm::dvec3(glm::dmat3(parent) * localPosD);
                nextWorld[3] = glm::vec4(glm::vec3(nextWorldPosD), 1.0f);
                if (!(nextLocal == transform.LocalMatrix &&
                      nextWorld == transform.WorldMatrix &&
                      nextWorldPosD == transform.WorldTranslationD)) {
                    transform.LocalMatrix = nextLocal;
                    transform.WorldMatrix = nextWorld;
                    transform.WorldTranslationD = nextWorldPosD;
                    ++transform.TransformEpoch;
                    if (changes) changes->push_back(current);
                    anyChanged = true;
                }
                if (!registry.all_of<HierarchyComponent>(current)) continue;
                for (auto child : registry.get<HierarchyComponent>(current).Children) {
                    const auto& hierarchy = registry.get<HierarchyComponent>(child);
                    pending.push_back({
                        child,
                        InheritedParentTransform(transform.WorldMatrix, hierarchy),
                        hierarchy.InheritTransform ? transform.WorldTranslationD : glm::dvec3(0.0)
                    });
                }
            }
            return anyChanged;
        }

        // Helper: Invokes custom lambda with variable signatures based on SFINAE / is_invocable_v
        template<typename... Components, typename View, typename Func>
        static void InvokeEntity(View& view, entt::entity entity, Func&& func, uint32_t threadNum) {
            // EnTT's tuple API omits empty tags and preserves requested constness.
            std::apply([&](auto&... components) {
                using F = std::decay_t<Func>;
                if constexpr (std::is_invocable_v<F, entt::entity, decltype(components)..., uint32_t>) func(entity, components..., threadNum);
                else if constexpr (std::is_invocable_v<F, entt::entity, decltype(components)...>) func(entity, components...);
                else if constexpr (std::is_invocable_v<F, decltype(components)..., uint32_t>) func(components..., threadNum);
                else if constexpr (std::is_invocable_v<F, decltype(components)...>) func(components...);
                else if constexpr (std::is_invocable_v<F, entt::entity, uint32_t>) func(entity, threadNum);
                else if constexpr (std::is_invocable_v<F, entt::entity>) func(entity);
                else static_assert(always_false<F>::value, "Invalid ParallelECS callback signature");
            }, view.get(entity));
        }
    };

}
