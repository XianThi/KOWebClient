#pragma once

#include "Game/PlayerCharacter.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class PlayerManager
{
public:
    explicit PlayerManager(asio::io_context& io) : m_io(io) {}

    std::shared_ptr<PlayerCharacter> Add(const std::string& name, std::string* error = nullptr);
    bool Remove(const std::string& name);
    std::shared_ptr<PlayerCharacter> Find(const std::string& name) const;
    std::vector<std::shared_ptr<PlayerCharacter>> All() const;
    void DisconnectAll();

    void SetConnectTimeout(std::chrono::milliseconds timeout) { m_connectTimeout = timeout; }
    // Yeni eklenen oyuncuların RunBlocking işleri bu havuzda çalışır.
    void SetWorkPool(ThreadPool* pool) { m_workPool = pool; }
    // Yeni eklenen oyunculara harita bake önbelleği verilir.
    void SetNavigation(NavigationService* service) { m_navigation = service; }
    // Aynı anda tutulabilecek karakter sayısı (0: sınırsız)
    void SetMaxPlayers(int maxPlayers) { m_maxPlayers = maxPlayers < 0 ? 0 : maxPlayers; }
    int GetMaxPlayers() const { return m_maxPlayers; }
    size_t Count() const;
    // Yeni eklenen oyunculara da uygulanır.
    void SetStageListener(PlayerCharacter::StageListener listener);

    nlohmann::json ToJson() const;

private:
    asio::io_context& m_io;
    std::chrono::milliseconds m_connectTimeout{10000};
    ThreadPool* m_workPool = nullptr;
    NavigationService* m_navigation = nullptr;
    std::atomic<int> m_maxPlayers{0};
    PlayerCharacter::StageListener m_stageListener;

    mutable std::mutex m_mutex;
    std::map<std::string, std::shared_ptr<PlayerCharacter>> m_players;

    struct BundleLock
    {
        uint32 owner = 0;
        int64_t until = 0;
        bool retired = false;
    };
    mutable std::mutex m_lootMutex;
    std::unordered_map<uint64_t, BundleLock> m_bundleLocks;
};
