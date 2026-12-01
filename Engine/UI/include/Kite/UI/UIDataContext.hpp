#pragma once
#include <Kite/UUID.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <functional>
#include <variant>
#include <type_traits>
#include <glm/glm.hpp>

namespace Kite {

    using UIDataValue = std::variant<int32_t, float, bool, std::string, glm::vec4>;

    class UIDataContext {
    public:
        UIDataContext() = default;
        explicit UIDataContext(const UIDataContext* parent) : m_ParentContext(parent) {}
        ~UIDataContext() = default;

        void SetParentContext(const UIDataContext* parent) { m_ParentContext = parent; }
        const UIDataContext* GetParentContext() const { return m_ParentContext; }

        void SetInt(std::string_view key, int32_t value) { m_Values[std::string(key)] = value; }
        void SetFloat(std::string_view key, float value) { m_Values[std::string(key)] = value; }
        void SetBool(std::string_view key, bool value) { m_Values[std::string(key)] = value; }
        void SetString(std::string_view key, std::string_view value) { m_Values[std::string(key)] = std::string(value); }
        void SetColor(std::string_view key, const glm::vec4& value) { m_Values[std::string(key)] = value; }

        template<typename T>
        void Set(std::string_view key, T&& value) {
            using Decayed = std::decay_t<T>;
            if constexpr (std::is_same_v<Decayed, int32_t> || std::is_same_v<Decayed, int>) {
                SetInt(key, static_cast<int32_t>(value));
            } else if constexpr (std::is_same_v<Decayed, float> || std::is_same_v<Decayed, double>) {
                SetFloat(key, static_cast<float>(value));
            } else if constexpr (std::is_same_v<Decayed, bool>) {
                SetBool(key, static_cast<bool>(value));
            } else if constexpr (std::is_convertible_v<T, std::string_view>) {
                SetString(key, std::string_view(value));
            } else if constexpr (std::is_same_v<Decayed, glm::vec4>) {
                SetColor(key, value);
            } else {
                m_Values[std::string(key)] = std::forward<T>(value);
            }
        }

        bool Has(std::string_view key) const {
            std::string k(key);
            if (m_Values.contains(k)) return true;
            return m_ParentContext ? m_ParentContext->Has(key) : false;
        }

        const UIDataValue* Get(std::string_view key) const {
            std::string k(key);
            auto it = m_Values.find(k);
            if (it != m_Values.end()) return &it->second;
            return m_ParentContext ? m_ParentContext->Get(key) : nullptr;
        }

        void RegisterAction(std::string_view actionName, std::function<void()> callback, UUID ownerId = UUID(0)) {
            m_Actions[std::string(actionName)] = ActionEntry{ std::move(callback), ownerId };
        }

        bool UnregisterAction(std::string_view actionName) {
            return m_Actions.erase(std::string(actionName)) > 0;
        }

        size_t UnregisterActionsByOwner(UUID ownerId) {
            if (static_cast<uint64_t>(ownerId) == 0) return 0;
            size_t removed = 0;
            for (auto it = m_Actions.begin(); it != m_Actions.end();) {
                if (it->second.OwnerId == ownerId) {
                    it = m_Actions.erase(it);
                    ++removed;
                } else {
                    ++it;
                }
            }
            return removed;
        }

        size_t ClearOwnedActions() {
            size_t removed = 0;
            for (auto it = m_Actions.begin(); it != m_Actions.end();) {
                if (static_cast<uint64_t>(it->second.OwnerId) != 0) {
                    it = m_Actions.erase(it);
                    ++removed;
                } else {
                    ++it;
                }
            }
            return removed;
        }

        void CopyValuesOnly(const UIDataContext& other) {
            if (this == &other) return;
            m_Values = other.m_Values;
            m_Actions.clear();
            m_ParentContext = nullptr;
        }

        bool TriggerAction(std::string_view actionName) const {
            auto it = m_Actions.find(std::string(actionName));
            if (it != m_Actions.end() && it->second.Callback) {
                auto cb = it->second.Callback;
                cb();
                return true;
            }
            return m_ParentContext ? m_ParentContext->TriggerAction(actionName) : false;
        }

        void Clear() {
            m_Values.clear();
            m_Actions.clear();
        }

    private:
        struct ActionEntry {
            std::function<void()> Callback;
            UUID OwnerId = UUID(0);
        };
        const UIDataContext* m_ParentContext = nullptr;
        std::unordered_map<std::string, UIDataValue> m_Values;
        std::unordered_map<std::string, ActionEntry> m_Actions;
    };

} // namespace Kite
