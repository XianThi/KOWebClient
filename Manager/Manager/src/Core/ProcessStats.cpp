#include "Core/ProcessStats.h"

#include <chrono>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace
{
#ifdef _WIN32
uint64_t FileTimeToUInt64(const FILETIME& ft)
{
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::mutex g_mutex;
uint64_t g_lastCpuTime = 0;   // 100 ns birimi (kernel + user)
uint64_t g_lastWallTime = 0;  // 100 ns birimi
double g_lastPercent = 0.0;
#endif
} // namespace

nlohmann::json ProcessStats::Sample()
{
#ifdef _WIN32
    HANDLE process = GetCurrentProcess();

    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));

    FILETIME creation{}, exitTime{}, kernel{}, user{}, now{};
    GetProcessTimes(process, &creation, &exitTime, &kernel, &user);
    GetSystemTimeAsFileTime(&now);

    uint64_t cpuTime = FileTimeToUInt64(kernel) + FileTimeToUInt64(user);
    uint64_t wallTime = FileTimeToUInt64(now);

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    unsigned cores = system.dwNumberOfProcessors ? system.dwNumberOfProcessors : 1;

    double percent;
    {
        std::lock_guard lock(g_mutex);
        if (g_lastWallTime != 0 && wallTime > g_lastWallTime)
        {
            double cpuDelta = static_cast<double>(cpuTime - g_lastCpuTime);
            double wallDelta = static_cast<double>(wallTime - g_lastWallTime);
            g_lastPercent = cpuDelta / wallDelta / cores * 100.0;
        }
        g_lastCpuTime = cpuTime;
        g_lastWallTime = wallTime;
        percent = g_lastPercent;
    }

    DWORD handles = 0;
    GetProcessHandleCount(process, &handles);

    // FILETIME (1601) -> Unix epoch milisaniye
    uint64_t startedAtMs = (FileTimeToUInt64(creation) - 116444736000000000ULL) / 10000ULL;

    return {
        {"pid", GetCurrentProcessId()},
        {"memoryBytes", memory.WorkingSetSize},
        {"privateBytes", memory.PrivateUsage},
        {"cpuPercent", static_cast<double>(static_cast<int>(percent * 10.0)) / 10.0},
        {"cpuTimeMs", cpuTime / 10000ULL},
        {"cores", cores},
        {"handles", handles},
        {"startedAt", startedAtMs},
    };
#else
    return nlohmann::json::object();
#endif
}

std::string ProcessStats::ExecutablePath()
{
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    int size = WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string path(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(length), path.data(), size, nullptr, nullptr);
    return path;
#else
    return {};
#endif
}
