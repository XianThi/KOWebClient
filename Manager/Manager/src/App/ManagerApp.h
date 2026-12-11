#pragma once

#include "App/CommandDispatcher.h"
#include "Core/Config.h"
#include "Data/PakDatabase.h"
#include "Game/PlayerManager.h"
#include "Core/ThreadPool.h"
#include "Net/NetworkService.h"
#include "Net/WebSocketClient.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

// Uygulamanın merkezi: Web (Node.js) bağlantısı, oyuncular, pak veritabanı ve komutlar.
//
// Web protokolü (JSON, WebSocket text frame):
//   Manager -> Web : {type:"hello"}, {type:"status"}, {type:"event"}, {type:"log"}, {type:"response"}
//   Web -> Manager : {type:"command", id, name, args}
class ManagerApp
{
public:
    static constexpr const char* kVersion = "0.8.7";

    ManagerApp(NetworkService& network, ThreadPool& characterPool, ThreadPool& workPool, ManagerConfig config, bool serviceMode);
    ~ManagerApp();

    void Start();
    void Stop();

    // Kapanma istenene kadar bekler. Konsol modunda ayrıca konsoldan komut okur ("quit" ile çıkılır).
    void Run();
    // Herhangi bir thread'den çağrılabilir (Web komutu, konsol, Ctrl+C / pencere kapatma).
    void RequestShutdown();

    CommandDispatcher& Commands() { return m_commands; }
    PlayerManager& Players() { return m_players; }
    PakDatabase& Pak() { return m_pak; }

    void SendEvent(const std::string& event, nlohmann::json data);

private:
    void RegisterCommands();
    nlohmann::json BuildStatus() const;
    void ConsoleLoop();

    void OnWebOpen();
    void OnWebMessage(const std::string& text);
    void OnWebClose(const std::string& reason, bool wasOpen);
    void SendToWeb(const nlohmann::json& message);
    void ScheduleStatus();

    NetworkService& m_network;
    ThreadPool& m_characterPool;
    ThreadPool& m_workPool;
    ManagerConfig m_config;
    bool m_serviceMode;
    CommandDispatcher m_commands;
    NavigationService m_navigation; // m_players'tan önce kurulur, sonra yıkılır
    PlayerManager m_players;
    PakDatabase m_pak;
    std::shared_ptr<WebSocketClient> m_web;
    asio::steady_timer m_statusTimer;
    std::chrono::steady_clock::time_point m_startTime;
    std::atomic<bool> m_running{false};

    std::mutex m_shutdownMutex;
    std::condition_variable m_shutdownCv;
    bool m_shutdownRequested = false;
};
