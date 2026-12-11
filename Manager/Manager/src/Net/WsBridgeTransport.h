#pragma once

#include "Net/AsioCommon.h"
#include "Net/ProxyConfig.h"
#include "Net/TransportConfig.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Windows WinHTTP tabanlı ws:// / wss:// ikili WebSocket taşıma katmanı.
// Hem ham ikili çerçeve (WsRaw) hem de KnightOnline-Godot KoResumeLink v1 (WsResumeV1, ?v=1) protokolünü destekler.
// Tüm callback'ler verilen ASIO strand üzerinde çağrılır.
class WsBridgeTransport : public std::enable_shared_from_this<WsBridgeTransport>
{
public:
    struct Handlers
    {
        std::function<void()> onConnected;
        std::function<void(const std::string& reason)> onConnectFailed;
        std::function<void(std::vector<uint8_t>)> onData;
        std::function<void(const std::string& reason)> onDisconnected;
    };

    WsBridgeTransport(Strand strand, TransportConfig config);
    ~WsBridgeTransport();

    void SetHandlers(Handlers handlers) { m_handlers = std::move(handlers); }
    void Connect(const std::string& targetHost, uint16_t targetPort, std::chrono::milliseconds timeout, const ProxyConfig& proxy = {});
    bool Send(const std::vector<uint8_t>& bytes);
    void Close();

private:
    void RunWorker(std::string targetHost, uint16_t targetPort, std::chrono::milliseconds timeout, ProxyConfig proxy);
    bool SendBinaryFrameLocked(const uint8_t* data, size_t size);
    bool HandleBinaryMessage(const std::vector<uint8_t>& msg, std::string& error);
    void ScheduleAckTimer();
    void SendAckIfDue(bool force);
    void NotifyFailed(const std::string& reason);
    void NotifyDisconnected(const std::string& reason);
    void CloseHandles();

    Strand m_strand;
    TransportConfig m_config;
    Handlers m_handlers;
    asio::steady_timer m_ackTimer;

    std::atomic<bool> m_closed{false};
    std::atomic<bool> m_connected{false};
    std::atomic<bool> m_notifiedEnd{false};

    // WinHTTP tanıtıcıları (void* = HINTERNET, başlıkta windows.h gerektirmemek için)
    std::mutex m_handleMutex;
    void* m_session = nullptr;
    void* m_connection = nullptr;
    void* m_request = nullptr;
    void* m_ws = nullptr;

    // Gönderim + KoResumeLink v1 sayaçları
    std::mutex m_sendMutex;
    bool m_welcomed = false;
    int64_t m_upTotal = 0;
    int64_t m_downReceived = 0;
    int64_t m_downAcked = 0;
    bool m_ackDue = false;
    uint16_t m_graceSec = 0;
    uint16_t m_heartbeatSec = 5;
};
