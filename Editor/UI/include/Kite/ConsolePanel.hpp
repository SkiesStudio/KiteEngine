#pragma once
#include <Kite/Log.hpp>
#include <Kite/Types.hpp>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct ConsoleMessage {
        std::string Timestamp;
        std::string LoggerName;
        std::string Message;
        LogLevel Level = LogLevel::Info;
    };

    class ConsolePanel {
    public:
        ConsolePanel();
        ~ConsolePanel();

        void OnImGuiRender(bool* p_open = nullptr);
        void Clear();
        bool GetClearOnPlay() const { return m_ClearOnPlay; }
        void GetMessageCounts(size_t& outInfos, size_t& outWarnings, size_t& outErrors) const;

    private:
        void AppendMessage(LogLevel level, std::string_view loggerName, std::string_view message);
        std::vector<ConsoleMessage> SnapshotMessages() const;

        mutable std::mutex m_Mutex;
        std::vector<ConsoleMessage> m_Messages;
        size_t m_MaxMessages = 1000;
        uint64_t m_SinkHandle = 0;
        bool m_AutoScroll = true;
        bool m_ShowTrace = true;
        bool m_ShowInfo = true;
        bool m_ShowWarn = true;
        bool m_ShowError = true;
        bool m_Collapse = false;
        bool m_ClearOnPlay = false;
        int m_SelectedMessageIndex = -1;
        char m_SearchFilter[128] = "";
    };

}
