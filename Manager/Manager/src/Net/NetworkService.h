#pragma once

#include "Net/AsioCommon.h"

#include <thread>
#include <vector>

// io_context ve onu çalıştıran thread havuzunun sahibi.
class NetworkService
{
public:
    explicit NetworkService(int threadCount);
    ~NetworkService();

    NetworkService(const NetworkService&) = delete;
    NetworkService& operator=(const NetworkService&) = delete;

    void Start();
    void Stop();

    asio::io_context& Context() { return m_io; }

private:
    asio::io_context m_io;
    asio::executor_work_guard<asio::io_context::executor_type> m_workGuard;
    std::vector<std::thread> m_threads;
    int m_threadCount;
};
