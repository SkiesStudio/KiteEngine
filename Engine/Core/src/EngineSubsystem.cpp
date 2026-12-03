#include <Kite/EngineSubsystem.hpp>

#include <algorithm>
#include <mutex>
#include <queue>
#include <unordered_map>
#include <utility>

namespace Kite {

    namespace {

        struct SubsystemNode {
            std::shared_ptr<IEngineSubsystem> Instance;
            std::vector<std::string> Dependencies;
            size_t RegistrationOrder = 0;
            bool Initialized = false;
        };

        struct RegistryState {
            mutable std::mutex Mutex;
            std::unordered_map<std::string, SubsystemNode> Nodes;
            std::vector<std::string> LastShutdownOrder;
            size_t NextOrder = 0;
        };

        RegistryState& GetState() {
            static RegistryState s_State;
            return s_State;
        }

        std::vector<std::string> ResolveStartupOrderLocked(
            const std::unordered_map<std::string, SubsystemNode>& nodes,
            std::string* outError) {
            if (nodes.empty()) {
                return {};
            }

            std::unordered_map<std::string, size_t> indegree;
            std::unordered_map<std::string, std::vector<std::string>> dependents;
            indegree.reserve(nodes.size());
            dependents.reserve(nodes.size());

            for (const auto& [name, _] : nodes) {
                indegree[name] = 0;
            }

            for (const auto& [name, node] : nodes) {
                for (const auto& dep : node.Dependencies) {
                    if (dep == name) {
                        if (outError) {
                            *outError = "EngineSubsystemRegistry: self-dependency on '" + name + "'";
                        }
                        return {};
                    }
                    if (nodes.find(dep) == nodes.end()) {
                        if (outError) {
                            *outError = "EngineSubsystemRegistry: subsystem '" + name + "' depends on missing '" + dep + "'";
                        }
                        return {};
                    }
                    ++indegree[name];
                    dependents[dep].push_back(name);
                }
            }

            using QueueItem = std::pair<size_t, std::string>;
            std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> ready;
            for (const auto& [name, deg] : indegree) {
                if (deg == 0) {
                    ready.emplace(nodes.at(name).RegistrationOrder, name);
                }
            }

            std::vector<std::string> order;
            order.reserve(nodes.size());
            while (!ready.empty()) {
                const auto [_, current] = ready.top();
                ready.pop();
                order.push_back(current);

                const auto depIt = dependents.find(current);
                if (depIt == dependents.end()) {
                    continue;
                }
                for (const auto& nextName : depIt->second) {
                    auto& deg = indegree[nextName];
                    if (deg > 0 && --deg == 0) {
                        ready.emplace(nodes.at(nextName).RegistrationOrder, nextName);
                    }
                }
            }

            if (order.size() != nodes.size()) {
                if (outError) {
                    *outError = "EngineSubsystemRegistry: cycle detected in subsystem dependencies";
                }
                return {};
            }
            return order;
        }

    } // namespace

    EngineSubsystemRegistry& EngineSubsystemRegistry::Get() {
        static EngineSubsystemRegistry s_Instance;
        return s_Instance;
    }

    bool EngineSubsystemRegistry::Register(std::shared_ptr<IEngineSubsystem> subsystem,
                                           std::vector<std::string> dependencies) {
        if (!subsystem) {
            return false;
        }
        const std::string name(subsystem->GetName());
        if (name.empty()) {
            return false;
        }

        // Deduplicate dependencies while preserving order
        std::vector<std::string> uniqueDeps;
        uniqueDeps.reserve(dependencies.size());
        for (const auto& dep : dependencies) {
            if (!dep.empty() && std::find(uniqueDeps.begin(), uniqueDeps.end(), dep) == uniqueDeps.end()) {
                uniqueDeps.push_back(dep);
            }
        }

        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        if (state.Nodes.find(name) != state.Nodes.end()) {
            return false;
        }

        SubsystemNode node;
        node.Instance = std::move(subsystem);
        node.Dependencies = std::move(uniqueDeps);
        node.RegistrationOrder = state.NextOrder++;
        node.Initialized = false;
        state.Nodes.emplace(name, std::move(node));
        return true;
    }

    bool EngineSubsystemRegistry::AddDependency(std::string_view subsystemName, std::string_view dependencyName) {
        if (subsystemName.empty() || dependencyName.empty()) {
            return false;
        }
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        auto it = state.Nodes.find(std::string(subsystemName));
        if (it == state.Nodes.end()) {
            return false;
        }
        const std::string depStr(dependencyName);
        auto& deps = it->second.Dependencies;
        if (std::find(deps.begin(), deps.end(), depStr) == deps.end()) {
            deps.push_back(depStr);
        }
        return true;
    }

    bool EngineSubsystemRegistry::Unregister(std::string_view name) {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        return state.Nodes.erase(std::string(name)) > 0;
    }

    bool EngineSubsystemRegistry::IsRegistered(std::string_view name) const {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        return state.Nodes.find(std::string(name)) != state.Nodes.end();
    }

    bool EngineSubsystemRegistry::IsInitialized(std::string_view name) const {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        const auto it = state.Nodes.find(std::string(name));
        return it != state.Nodes.end() && it->second.Initialized;
    }

    std::vector<std::string> EngineSubsystemRegistry::ResolveStartupOrder(std::string* outError) const {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        return ResolveStartupOrderLocked(state.Nodes, outError);
    }

    bool EngineSubsystemRegistry::InitAll(std::string* outError) {
        std::vector<std::string> order;
        {
            auto& state = GetState();
            std::lock_guard<std::mutex> lock(state.Mutex);
            if (state.Nodes.empty()) {
                return true;
            }
            order = ResolveStartupOrderLocked(state.Nodes, outError);
            if (order.empty()) {
                return false;
            }
        }

        std::vector<std::string> initializedNow;
        initializedNow.reserve(order.size());

        auto rollback = [&]() {
            for (auto it = initializedNow.rbegin(); it != initializedNow.rend(); ++it) {
                std::shared_ptr<IEngineSubsystem> instance;
                {
                    auto& state = GetState();
                    std::lock_guard<std::mutex> lock(state.Mutex);
                    auto nodeIt = state.Nodes.find(*it);
                    if (nodeIt != state.Nodes.end() && nodeIt->second.Initialized) {
                        nodeIt->second.Initialized = false;
                        instance = nodeIt->second.Instance;
                    }
                }
                if (instance) {
                    instance->OnShutdown();
                }
            }
        };

        for (const auto& name : order) {
            std::shared_ptr<IEngineSubsystem> instance;
            bool alreadyInitialized = false;
            {
                auto& state = GetState();
                std::lock_guard<std::mutex> lock(state.Mutex);
                auto nodeIt = state.Nodes.find(name);
                if (nodeIt == state.Nodes.end()) {
                    continue;
                }
                alreadyInitialized = nodeIt->second.Initialized;
                instance = nodeIt->second.Instance;
            }
            if (alreadyInitialized || !instance) {
                continue;
            }
            if (!instance->OnInit()) {
                if (outError) {
                    *outError = "EngineSubsystemRegistry: subsystem '" + name + "' OnInit() failed";
                }
                rollback();
                return false;
            }
            {
                auto& state = GetState();
                std::lock_guard<std::mutex> lock(state.Mutex);
                auto nodeIt = state.Nodes.find(name);
                if (nodeIt != state.Nodes.end()) {
                    nodeIt->second.Initialized = true;
                }
            }
            initializedNow.push_back(name);
        }

        return true;
    }

    void EngineSubsystemRegistry::ShutdownAll() {
        std::vector<std::string> order;
        {
            auto& state = GetState();
            std::lock_guard<std::mutex> lock(state.Mutex);
            if (state.Nodes.empty()) {
                return;
            }
            order = ResolveStartupOrderLocked(state.Nodes, nullptr);
            if (order.empty()) {
                // Fallback to reverse registration order if a dependency wasn't resolved cleanly
                std::vector<std::pair<size_t, std::string>> byOrder;
                byOrder.reserve(state.Nodes.size());
                for (const auto& [name, node] : state.Nodes) {
                    byOrder.emplace_back(node.RegistrationOrder, name);
                }
                std::sort(byOrder.begin(), byOrder.end(),
                    [](const auto& a, const auto& b) { return a.first < b.first; });
                for (const auto& [_, name] : byOrder) {
                    order.push_back(name);
                }
            }
        }

        std::vector<std::string> executed;
        executed.reserve(order.size());
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            std::shared_ptr<IEngineSubsystem> instance;
            {
                auto& state = GetState();
                std::lock_guard<std::mutex> lock(state.Mutex);
                auto nodeIt = state.Nodes.find(*it);
                if (nodeIt != state.Nodes.end() && nodeIt->second.Initialized) {
                    nodeIt->second.Initialized = false;
                    instance = nodeIt->second.Instance;
                }
            }
            if (instance) {
                instance->OnShutdown();
                executed.push_back(*it);
            }
        }

        {
            auto& state = GetState();
            std::lock_guard<std::mutex> lock(state.Mutex);
            state.LastShutdownOrder = std::move(executed);
        }
    }

    std::vector<std::string> EngineSubsystemRegistry::GetLastShutdownOrder() const {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        return state.LastShutdownOrder;
    }

    void EngineSubsystemRegistry::ResetForTests() {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Nodes.clear();
        state.LastShutdownOrder.clear();
        state.NextOrder = 0;
    }

} // namespace Kite
