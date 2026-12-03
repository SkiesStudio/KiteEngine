#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/KeyCodes.hpp>
#include <Kite/Input.hpp>
#include <unordered_set>
#include <vector>
#include <utility>

namespace Kite {

    struct SimulationInputSnapshot {
        std::unordered_set<KeyCode> KeysDown;
        std::unordered_set<KeyCode> KeysJustPressed;
        std::unordered_set<KeyCode> KeysJustReleased;

        std::unordered_set<MouseCode> MouseButtonsDown;
        std::unordered_set<MouseCode> MouseButtonsJustPressed;
        std::unordered_set<MouseCode> MouseButtonsJustReleased;

        std::pair<float, float> MousePosition{ 0.0f, 0.0f };
        std::pair<float, float> MouseDelta{ 0.0f, 0.0f };
        float MouseScrollY = 0.0f;

        bool IsKeyDown(KeyCode key) const {
            return KeysDown.find(key) != KeysDown.end();
        }

        bool IsKeyJustPressed(KeyCode key) const {
            return KeysJustPressed.find(key) != KeysJustPressed.end();
        }

        bool IsKeyJustReleased(KeyCode key) const {
            return KeysJustReleased.find(key) != KeysJustReleased.end();
        }

        bool IsMouseButtonDown(MouseCode button) const {
            return MouseButtonsDown.find(button) != MouseButtonsDown.end();
        }

        bool IsMouseButtonJustPressed(MouseCode button) const {
            return MouseButtonsJustPressed.find(button) != MouseButtonsJustPressed.end();
        }

        bool IsMouseButtonJustReleased(MouseCode button) const {
            return MouseButtonsJustReleased.find(button) != MouseButtonsJustReleased.end();
        }
    };

    class SimulationInputAdapter {
    public:
        KITE_API SimulationInputAdapter();
        KITE_API ~SimulationInputAdapter();

        // Hardware state polling / latching
        KITE_API void PollHardwareState();

        // Synthetic injection (for automated unit testing and headless tests)
        KITE_API void InjectKeyPress(KeyCode key);
        KITE_API void InjectKeyRelease(KeyCode key);
        KITE_API void InjectMouseButtonPress(MouseCode button);
        KITE_API void InjectMouseButtonRelease(MouseCode button);
        KITE_API void SetMousePosition(float x, float y);
        KITE_API void InjectMouseDelta(float dx, float dy);
        KITE_API void SetMouseScrollY(float scrollY);

        // Prepares snapshots for the fixed ticks in the current frame
        KITE_API void PrepareTickSnapshots(uint32_t tickCount);

        // Activates the snapshot for tick index [0 .. tickCount - 1]
        KITE_API void ActivateTickContext(uint32_t tickIndex);

        // Restores host input context
        KITE_API void DeactivateTickContext();

        // Discards all pending edge triggers and held keys (e.g. on pause / resume)
        KITE_API void Flush();
        KITE_API void DiscardEdges();

        KITE_API const SimulationInputSnapshot& GetCurrentSnapshot() const;
        const SimulationInputSnapshot& GetHardwareState() const { return m_CurrentHardwareState; }

        static SimulationInputAdapter* GetActiveAdapter() { return s_ActiveAdapter; }

    private:
        SimulationInputSnapshot m_CurrentHardwareState;
        std::unordered_set<KeyCode> m_LatchedPresses;
        std::unordered_set<KeyCode> m_LatchedReleases;
        std::unordered_set<MouseCode> m_LatchedMousePresses;
        std::unordered_set<MouseCode> m_LatchedMouseReleases;

        std::vector<SimulationInputSnapshot> m_TickSnapshots;
        size_t m_ActiveSnapshotIndex = 0;
        bool m_ContextActive = false;

        const InputContext* m_PreviousInputContext = nullptr;
        SimulationInputAdapter* m_PreviousAdapter = nullptr;
        bool m_SuppressHardwareEdges = false;
        float m_PendingScroll = 0.0f;
        std::pair<float, float> m_PendingMouseDelta{ 0.0f, 0.0f };
        std::pair<float, float> m_LastMousePos{ 0.0f, 0.0f };
        bool m_HasLastMousePos = false;
        bool m_SuppressNextMouseDelta = false;
        CursorMode m_LastCursorMode = CursorMode::Normal;
        InputContext m_TickInputContext;

        inline static SimulationInputAdapter* s_ActiveAdapter = nullptr;
    };

}
