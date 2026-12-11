#include "Core/ThreadPool.h"
#include "Core/Logger.h"

#include <algorithm>

thread_local ThreadPool::Worker* ThreadPool::s_currentWorker = nullptr;
thread_local int ThreadPool::s_busyDepth = 0;

int ThreadPool::AutoThreadCount()
{
    const unsigned cores = std::thread::hardware_concurrency();
    return std::clamp(static_cast<int>(cores), 2, 64);
}

int64_t ThreadPool::NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

ThreadPool::ThreadPool(std::string name, int threadCount)
    : m_name(std::move(name))
    , m_threadCount(threadCount > 0 ? std::min(threadCount, 256) : AutoThreadCount())
{
}

ThreadPool::~ThreadPool()
{
    Stop();
}

void ThreadPool::Start()
{
    if (!m_threads.empty())
        return;

    m_stopping = false;
    m_io.restart();
    m_workGuard = std::make_unique<asio::executor_work_guard<asio::io_context::executor_type>>(asio::make_work_guard(m_io));
    m_workers.clear();
    for (int i = 0; i < m_threadCount; ++i)
        m_workers.push_back(std::make_unique<Worker>());
    for (int i = 0; i < m_threadCount; ++i)
        m_threads.emplace_back([this, i] { WorkerMain(i); });
    m_watchdog = std::thread([this] { WatchdogMain(); });

    LOG_INFO("{} havuzu başlatıldı ({} thread)", m_name, m_threadCount);
}

void ThreadPool::Stop()
{
    if (m_threads.empty())
        return;

    {
        std::lock_guard lock(m_watchdogMutex);
        m_stopping = true;
    }
    m_watchdogCv.notify_all();
    if (m_watchdog.joinable())
        m_watchdog.join();

    m_workGuard.reset();
    m_io.stop();
    for (auto& thread : m_threads)
    {
        if (thread.joinable())
            thread.join();
    }
    m_threads.clear();
}

void ThreadPool::WorkerMain(int index)
{
    s_currentWorker = m_workers[static_cast<size_t>(index)].get();
    for (;;)
    {
        try
        {
            m_io.run();
            break;
        }
        catch (const std::exception& ex)
        {
            // Bir işin hatası thread'i öldürmez; diğer karakterler etkilenmez.
            LOG_ERROR("{} havuzu thread #{} hata yakaladı: {}", m_name, index, ex.what());
        }
    }
    s_currentWorker = nullptr;
}

void ThreadPool::Post(std::string label, std::function<void()> work)
{
    asio::post(m_io, [label = std::move(label), work = std::move(work)] {
        BusyScope busy(label);
        work();
    });
}

void ThreadPool::Post(std::string label, std::function<void()> work, Strand strand, std::function<void()> done)
{
    asio::post(m_io, [label = std::move(label), work = std::move(work), strand, done = std::move(done)]() mutable {
        {
            BusyScope busy(label);
            work();
        }
        if (done)
            asio::post(strand, std::move(done));
    });
}

nlohmann::json ThreadPool::StatsJson() const
{
    int busy = 0;
    uint64_t tasks = 0;
    for (const auto& worker : m_workers)
    {
        if (worker->busySinceMs.load() != 0)
            ++busy;
        tasks += worker->tasks.load();
    }
    return {
        {"name", m_name},
        {"threads", m_threadCount},
        {"busy", busy},
        {"tasks", tasks},
        {"stalled", m_stallCount.load()},
    };
}

// ------------------------------------------------------------------------------------------------

ThreadPool::BusyScope::BusyScope(std::string_view label)
{
    Worker* worker = s_currentWorker;
    if (!worker)
        return;
    m_active = true;
    if (s_busyDepth++ > 0)
        return; // iç içe: dış etiket korunur
    {
        std::lock_guard lock(worker->labelMutex);
        worker->label.assign(label);
    }
    worker->busySinceMs = NowMs();
}

ThreadPool::BusyScope::~BusyScope()
{
    if (!m_active)
        return;
    if (--s_busyDepth > 0)
        return;
    Worker* worker = s_currentWorker;
    worker->busySinceMs = 0;
    ++worker->tasks;
}

void ThreadPool::WatchdogMain()
{
    std::unique_lock lock(m_watchdogMutex);
    bool allStalledReported = false;
    while (!m_watchdogCv.wait_for(lock, std::chrono::milliseconds(250), [this] { return m_stopping; }))
    {
        const int64_t now = NowMs();
        const int64_t threshold = m_stallThreshold.load().count();
        auto isStalled = [&](const Worker& worker) {
            const int64_t since = worker.busySinceMs.load();
            return since != 0 && now - since >= threshold;
        };
        int stalled = 0;
        for (const auto& worker : m_workers)
            stalled += isStalled(*worker) ? 1 : 0;

        for (size_t i = 0; i < m_workers.size(); ++i)
        {
            Worker& worker = *m_workers[i];
            const int64_t since = worker.busySinceMs.load();
            if (!isStalled(worker))
            {
                worker.stallReported = false;
                continue;
            }
            if (worker.stallReported)
                continue;
            worker.stallReported = true;
            ++m_stallCount;

            std::string label;
            {
                std::lock_guard labelLock(worker.labelMutex);
                label = worker.label;
            }
            LOG_WARN("{} havuzu: thread #{} {} ms'dir '{}' işinde takılı; diğer işler kalan {} thread'de sürüyor",
                m_name, i, since ? now - since : 0, label, m_threadCount - stalled);
        }

        const bool allStalled = stalled == m_threadCount && stalled > 0;
        if (allStalled && !allStalledReported)
            LOG_ERROR("{} havuzu: {} thread'in hepsi takılı! Engelleyen işleri iş havuzuna (RunBlocking) taşıyın veya thread sayısını artırın.",
                m_name, m_threadCount);
        allStalledReported = allStalled;
    }
}
