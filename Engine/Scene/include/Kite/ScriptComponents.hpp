#pragma once
#include <Kite/Export.hpp>

#include <Kite/UUID.hpp>
#include <Kite/ScriptField.hpp>
#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Kite {

    class ScriptableEntity;

    // Header-only mutation epoch incremented by ScriptStackComponent mutators so SceneScriptBridge skips steady-state scans.
    inline std::atomic<uint64_t>& GetScriptSlotMutationEpoch() noexcept {
        static std::atomic<uint64_t> s_Epoch{ 1 };
        return s_Epoch;
    }
    inline void NotifyScriptSlotMutated() noexcept {
        GetScriptSlotMutationEpoch().fetch_add(1, std::memory_order_relaxed);
    }

    class ScriptRuntimeHandle {
    public:
        using DestroyerFn = void (*)(ScriptableEntity*);

        ScriptRuntimeHandle() = default;
        ScriptRuntimeHandle(ScriptableEntity* instance, DestroyerFn destroyer) noexcept
            : m_Instance(instance), m_Destroyer(destroyer) {}
        ~ScriptRuntimeHandle() { Reset(); }

        // Copying a serialized or cloned component must never alias live script pointers across scenes/modules.
        ScriptRuntimeHandle(const ScriptRuntimeHandle&) noexcept {}
        ScriptRuntimeHandle& operator=(const ScriptRuntimeHandle& other) noexcept {
            if (this != &other) {
                Reset();
            }
            return *this;
        }

        ScriptRuntimeHandle(ScriptRuntimeHandle&& other) noexcept
            : m_Instance(other.m_Instance), m_Destroyer(other.m_Destroyer) {
            other.m_Instance = nullptr;
            other.m_Destroyer = nullptr;
        }

        ScriptRuntimeHandle& operator=(ScriptRuntimeHandle&& other) noexcept {
            if (this != &other) {
                Reset();
                m_Instance = other.m_Instance;
                m_Destroyer = other.m_Destroyer;
                other.m_Instance = nullptr;
                other.m_Destroyer = nullptr;
            }
            return *this;
        }

        void Reset() noexcept {
            if (m_Instance) {
                if (m_Destroyer) {
                    m_Destroyer(m_Instance);
                } else {
                    DestroyUnbound(m_Instance);
                }
                m_Instance = nullptr;
            }
            m_Destroyer = nullptr;
        }

        ScriptableEntity* Release() noexcept {
            ScriptableEntity* released = m_Instance;
            m_Instance = nullptr;
            m_Destroyer = nullptr;
            return released;
        }

        ScriptableEntity* Get() const noexcept { return m_Instance; }
        explicit operator bool() const noexcept { return m_Instance != nullptr; }

    private:
        KITE_API static void DestroyUnbound(ScriptableEntity* instance) noexcept;
        ScriptableEntity* m_Instance = nullptr;
        DestroyerFn m_Destroyer = nullptr;
    };

    struct ScriptSlot {
        UUID SlotID;
        std::string ScriptName = "NativeScript";
        bool Enabled = true;
        int32_t ExecutionOrder = 0;

        ScriptRuntimeHandle Runtime;
        ScriptableEntity* (*InstantiateScript)() = nullptr;
        void (*DestroyScript)(ScriptableEntity*) = nullptr;
        bool Created = false;
        bool ActiveEnabled = false;

        // Edit Mode & Serialization Field Buffers
        std::unordered_map<std::string, float> FloatFields;
        std::unordered_map<std::string, int> IntFields;
        std::unordered_map<std::string, bool> BoolFields;
        std::unordered_map<std::string, glm::vec3> Vec3Fields;
        std::unordered_map<std::string, std::string> StringFields;
        std::unordered_map<std::string, UUID> EntityFields;

        ScriptSlot() = default;
        ScriptSlot(const ScriptSlot&) = default;
        ScriptSlot& operator=(const ScriptSlot&) = default;
        ScriptSlot(ScriptSlot&& other) noexcept
            : SlotID(other.SlotID)
            , ScriptName(std::move(other.ScriptName))
            , Enabled(other.Enabled)
            , ExecutionOrder(other.ExecutionOrder)
            , Runtime(std::move(other.Runtime))
            , InstantiateScript(other.InstantiateScript)
            , DestroyScript(other.DestroyScript)
            , Created(other.Created)
            , ActiveEnabled(other.ActiveEnabled)
            , FloatFields(std::move(other.FloatFields))
            , IntFields(std::move(other.IntFields))
            , BoolFields(std::move(other.BoolFields))
            , Vec3Fields(std::move(other.Vec3Fields))
            , StringFields(std::move(other.StringFields))
            , EntityFields(std::move(other.EntityFields)) {
            other.Created = false;
            other.ActiveEnabled = false;
        }
        ScriptSlot& operator=(ScriptSlot&& other) noexcept {
            if (this != &other) {
                SlotID = other.SlotID;
                ScriptName = std::move(other.ScriptName);
                Enabled = other.Enabled;
                ExecutionOrder = other.ExecutionOrder;
                Runtime = std::move(other.Runtime);
                InstantiateScript = other.InstantiateScript;
                DestroyScript = other.DestroyScript;
                Created = other.Created;
                ActiveEnabled = other.ActiveEnabled;
                FloatFields = std::move(other.FloatFields);
                IntFields = std::move(other.IntFields);
                BoolFields = std::move(other.BoolFields);
                Vec3Fields = std::move(other.Vec3Fields);
                StringFields = std::move(other.StringFields);
                EntityFields = std::move(other.EntityFields);
                other.Created = false;
                other.ActiveEnabled = false;
            }
            return *this;
        }
        explicit ScriptSlot(const std::string& scriptName, int32_t executionOrder = 0, bool enabled = true)
            : Enabled(enabled), ExecutionOrder(executionOrder) {
            Bind(scriptName);
        }

        KITE_API void Bind(const std::string& scriptName, bool resetDefaults = false);
        KITE_API void ResetFieldsToDefaults();
        KITE_API void ClearFields();
        KITE_API void ApplyFieldDefaults(const std::vector<ScriptField>& fields, bool overwriteExisting);
        KITE_API void SyncFieldsToInstance();
        KITE_API void SyncFieldsFromInstance();
        void DestroyInstance() noexcept {
            Runtime.Reset();
            Created = false;
            ActiveEnabled = false;
        }
        ScriptableEntity* GetInstance() const noexcept { return Runtime.Get(); }

        template<typename T>
        void Bind(const std::string& name = "") {
            std::string actualName = name.empty() ? typeid(T).name() : name;
            const bool classChanged = !ScriptName.empty() && ScriptName != actualName;
            ScriptName = actualName;
            InstantiateScript = []() -> ScriptableEntity* { return static_cast<ScriptableEntity*>(new T()); };
            DestroyScript = [](ScriptableEntity* instance) { delete static_cast<T*>(instance); };
            if (classChanged) {
                ClearFields();
            }
            ScriptFieldRegistry fieldReg;
            if constexpr (requires(ScriptFieldRegistry& reg) { T::RegisterFields(reg); }) {
                T::RegisterFields(fieldReg);
            }
            ApplyFieldDefaults(fieldReg.GetFields(), false);
        }
    };

    static_assert(std::is_nothrow_move_constructible_v<ScriptSlot>,
                  "ScriptSlot must be nothrow move-constructible so vector reallocation preserves ScriptRuntimeHandle");

    struct ScriptStackComponent {
        std::vector<ScriptSlot> Slots;

        ScriptStackComponent() = default;
        explicit ScriptStackComponent(const std::string& scriptName, int32_t executionOrder = 0, bool enabled = true) {
            AddScript(scriptName, executionOrder, enabled);
        }

        ScriptSlot& AddScript(const std::string& scriptName, int32_t executionOrder = 0, bool enabled = true) {
            Slots.emplace_back(scriptName, executionOrder, enabled);
            NotifyScriptSlotMutated();
            return Slots.back();
        }

        template<typename T>
        ScriptSlot& AddScript(const std::string& name = "", int32_t executionOrder = 0, bool enabled = true) {
            ScriptSlot slot;
            slot.Enabled = enabled;
            slot.ExecutionOrder = executionOrder;
            slot.Bind<T>(name);
            Slots.push_back(std::move(slot));
            NotifyScriptSlotMutated();
            return Slots.back();
        }

        ScriptSlot* FindSlot(UUID slotID) {
            for (auto& slot : Slots) {
                if (slot.SlotID == slotID) {
                    NotifyScriptSlotMutated();
                    return &slot;
                }
            }
            return nullptr;
        }

        const ScriptSlot* FindSlot(UUID slotID) const {
            for (const auto& slot : Slots) {
                if (slot.SlotID == slotID) return &slot;
            }
            return nullptr;
        }

        ScriptSlot* FindScript(std::string_view scriptName) {
            for (auto& slot : Slots) {
                if (slot.ScriptName == scriptName) {
                    NotifyScriptSlotMutated();
                    return &slot;
                }
            }
            return nullptr;
        }

        const ScriptSlot* FindScript(std::string_view scriptName) const {
            for (const auto& slot : Slots) {
                if (slot.ScriptName == scriptName) return &slot;
            }
            return nullptr;
        }

        template<typename T>
        T* GetScript() const {
            for (const auto& slot : Slots) {
                if (auto* cast = dynamic_cast<T*>(slot.GetInstance())) {
                    return cast;
                }
            }
            return nullptr;
        }

        bool RemoveSlot(UUID slotID) {
            for (auto it = Slots.begin(); it != Slots.end(); ++it) {
                if (it->SlotID == slotID) {
                    Slots.erase(it);
                    NotifyScriptSlotMutated();
                    return true;
                }
            }
            return false;
        }

        ScriptSlot* PrimarySlot() noexcept {
            if (Slots.empty()) return nullptr;
            NotifyScriptSlotMutated();
            return &Slots.front();
        }
        const ScriptSlot* PrimarySlot() const noexcept { return Slots.empty() ? nullptr : &Slots.front(); }
        bool Empty() const noexcept { return Slots.empty(); }
    };

} // namespace Kite
