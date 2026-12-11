#pragma once

#include "Net/AsioCommon.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

// Kendi io_context'ini N thread ile çalıştıran havuz.
//
// Karakter havuzu: her karakter bu io_context üzerinde kendi strand'ine sahiptir. Strand bir karakterin
// işlerini sıraya koyar ama hangi thread'de çalışacağını sabitlemez; bu yüzden bir karakter aynı anda en fazla
// bir thread tutar, diğer karakterler kalan thread'lerde çalışmaya devam eder.
// İş havuzu: engelleyen işler (HTTP, dosya, ağır hesap) için; karakter strand'lerini bekletmemek içindir.
//
// Bekçi: BusyScope ile işaretlenen bir iş eşik süresinden (varsayılan 2 sn) uzun sürerse etiketiyle loglanır.
class ThreadPool
{
public:
    // threadCount <= 0: çekirdek sayısı (en az 2, en fazla 64)
    ThreadPool(std::string name, int threadCount);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void Start();
    // Bekleyen işler bırakılır; çalışan işlerin bitmesi beklenir.
    void Stop();

    asio::io_context& Context() { return m_io; }
    const std::string& GetName() const { return m_name; }
    int ThreadCount() const { return m_threadCount; }

    void SetStallThreshold(std::chrono::milliseconds threshold) { m_stallThreshold = threshold; }

    // İşi havuzda çalıştırır. label: takılırsa logda görünecek ad.
    void Post(std::string label, std::function<void()> work);
    // İşi havuzda çalıştırır, ardından done'ı verilen strand'de çalıştırır.
    void Post(std::string label, std::function<void()> work, Strand strand, std::function<void()> done);

    // {name, threads, busy, tasks, stalled}
    nlohmann::json StatsJson() const;

    static int AutoThreadCount();

    // Kapsam boyunca bu thread'in "label" işini çalıştırdığını işaretler (havuz thread'i değilse etkisiz).
    // İç içe kullanımda en dıştaki etiket geçerlidir.
    class BusyScope
    {
    public:
        explicit BusyScope(std::string_view label);
        ~BusyScope();
        BusyScope(const BusyScope&) = delete;
        BusyScope& operator=(const BusyScope&) = delete;

    private:
        bool m_active = false;
    };

private:
    struct Worker
    {
        std::atomic<int64_t> busySinceMs{0}; // 0: boşta
        std::atomic<uint64_t> tasks{0};
        std::mutex labelMutex;
        std::string label;
        bool stallReported = false; // yalnızca bekçi thread'i kullanır
    };

    // Bu thread bir havuz thread'iyse kendi Worker kaydı (BusyScope için)
    static thread_local Worker* s_currentWorker;
    static thread_local int s_busyDepth;

    void WorkerMain(int index);
    void WatchdogMain();
    static int64_t NowMs();

    std::string m_name;
    int m_threadCount;
    asio::io_context m_io;
    std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> m_workGuard;
    std::vector<std::unique_ptr<Worker>> m_workers;
    std::vector<std::thread> m_threads;
    std::atomic<std::chrono::milliseconds> m_stallThreshold{std::chrono::milliseconds(2000)};
    std::atomic<uint64_t> m_stallCount{0};

    std::thread m_watchdog;
    std::mutex m_watchdogMutex;
    std::condition_variable m_watchdogCv;
    bool m_stopping = false;
};
