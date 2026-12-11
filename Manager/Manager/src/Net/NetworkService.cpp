#include "Net/NetworkService.h"
#include "Core/Logger.h"

NetworkService::NetworkService(int threadCount)
    : m_workGuard(asio::make_work_guard(m_io))
    , m_threadCount(threadCount < 1 ? 1 : threadCount)
{
}

NetworkService::~NetworkService()
{
    Stop();
}

void NetworkService::Start()
{
    if (!m_threads.empty())
        return;

    for (int i = 0; i < m_threadCount; ++i)
    {
        m_threads.emplace_back([this, i] {
            for (;;)
            {
                try
                {
                    m_io.run();
                    break;
                }
                catch (const std::exception& ex)
                {
                    LOG_ERROR("Network thread #{} hata yakaladı: {}", i, ex.what());
                }
            }
        });
    }
    LOG_INFO("NetworkService başlatıldı ({} thread)", m_threadCount);
}

void NetworkService::Stop()
{
    if (m_threads.empty())
        return;

    m_workGuard.reset();
    m_io.stop();
    for (auto& thread : m_threads)
    {
        if (thread.joinable())
            thread.join();
    }
    m_threads.clear();
}
