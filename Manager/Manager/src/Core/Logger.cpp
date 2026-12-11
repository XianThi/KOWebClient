#include "Core/Logger.h"

#include <chrono>
#include <cstdio>
#include <ctime>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{
// Sink içinden tekrar log yazılırsa sonsuz döngüye girmeyi engeller.
thread_local bool t_insideSink = false;

#ifdef _WIN32
WORD ColorOf(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Debug:   return FOREGROUND_INTENSITY;
    case LogLevel::Info:    return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    case LogLevel::Warning: return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case LogLevel::Error:   return FOREGROUND_RED | FOREGROUND_INTENSITY;
    }
    return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
}
#endif
} // namespace

const char* ToString(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Debug:   return "debug";
    case LogLevel::Info:    return "info";
    case LogLevel::Warning: return "warning";
    case LogLevel::Error:   return "error";
    }
    return "info";
}

Logger& Logger::Instance()
{
    static Logger instance;
    return instance;
}

void Logger::SetSink(Sink sink)
{
    std::lock_guard lock(m_mutex);
    m_sink = std::move(sink);
}

void Logger::Write(LogLevel level, const std::string& message)
{
    if (level < m_minLevel)
        return;

    std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char timeText[16];
    std::strftime(timeText, sizeof(timeText), "%H:%M:%S", &local);

    Sink sink;
    {
        std::lock_guard lock(m_mutex);
#ifdef _WIN32
        HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
        SetConsoleTextAttribute(console, ColorOf(level));
#endif
        std::printf("[%s] [%-7s] %s\n", timeText, ToString(level), message.c_str());
#ifdef _WIN32
        SetConsoleTextAttribute(console, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
#endif
        std::fflush(stdout);
        sink = m_sink;
    }

    if (sink && !t_insideSink)
    {
        t_insideSink = true;
        try
        {
            sink(level, message);
        }
        catch (...)
        {
        }
        t_insideSink = false;
    }
}
