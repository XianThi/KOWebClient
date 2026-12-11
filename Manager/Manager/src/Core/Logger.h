#pragma once

#include <atomic>
#include <format>
#include <functional>
#include <mutex>
#include <string>

enum class LogLevel : int
{
    Debug = 0,
    Info,
    Warning,
    Error,
};

const char* ToString(LogLevel level);

// Thread-safe konsol logger'ı. Ek olarak bir "sink" tanımlanabilir (ör. logları Web yöneticisine iletmek için).
class Logger
{
public:
    using Sink = std::function<void(LogLevel, const std::string&)>;

    static Logger& Instance();

    void SetMinLevel(LogLevel level) { m_minLevel = level; }
    LogLevel GetMinLevel() const { return m_minLevel; }
    void SetSink(Sink sink);

    void Write(LogLevel level, const std::string& message);

    template <typename... Args>
    void Log(LogLevel level, std::format_string<Args...> fmt, Args&&... args)
    {
        if (level < m_minLevel)
            return;
        Write(level, std::format(fmt, std::forward<Args>(args)...));
    }

private:
    Logger() = default;

    std::mutex m_mutex;
    Sink m_sink;
    std::atomic<LogLevel> m_minLevel{LogLevel::Debug};
};

#define LOG_DEBUG(...) ::Logger::Instance().Log(::LogLevel::Debug, __VA_ARGS__)
#define LOG_INFO(...)  ::Logger::Instance().Log(::LogLevel::Info, __VA_ARGS__)
#define LOG_WARN(...)  ::Logger::Instance().Log(::LogLevel::Warning, __VA_ARGS__)
#define LOG_ERROR(...) ::Logger::Instance().Log(::LogLevel::Error, __VA_ARGS__)
