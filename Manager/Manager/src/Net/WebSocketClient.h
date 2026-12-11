#pragma once

#include "Net/AsioCommon.h"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

// Asio üzerinde minimal RFC 6455 WebSocket istemcisi (yalnızca ws://, TLS yok).
// Bağlantı koparsa otomatik yeniden bağlanır. Callback'ler kendi strand'i üzerinde çalışır.
class WebSocketClient : public std::enable_shared_from_this<WebSocketClient>
{
public:
    struct Handlers
    {
        std::function<void()> onOpen;
        std::function<void(const std::string&)> onMessage;
        // wasOpen: bağlantı açılmıştı ve koptu (false ise bağlanma denemesi başarısız oldu)
        std::function<void(const std::string& reason, bool wasOpen)> onClose;
    };

    explicit WebSocketClient(asio::io_context& io);

    void SetHandlers(Handlers handlers) { m_handlers = std::move(handlers); }
    // 0 verilirse otomatik yeniden bağlanma kapanır.
    void SetReconnectDelay(std::chrono::milliseconds delay) { m_reconnectDelay = delay; }

    bool Start(const std::string& url, std::string* error = nullptr);
    void Stop();

    bool SendText(std::string text);
    bool IsOpen() const { return m_state == State::Open; }

private:
    enum class State : uint8_t
    {
        Idle,
        Connecting,
        Handshaking,
        Open,
        Closed,
    };

    void DoConnect();
    void DoHandshake(uint64_t generation);
    void OnHandshakeResponse(uint64_t generation, std::size_t headerSize);
    void DoRead(uint64_t generation);
    bool ProcessFrames(uint64_t generation);
    void HandleFrame(uint8_t opcode, std::vector<uint8_t>&& payload);
    void SendFrame(uint8_t opcode, const void* data, size_t size);
    void DoWrite(uint64_t generation);
    void ScheduleKeepAlive(uint64_t generation);
    void Fail(const std::string& reason);

    Strand m_strand;
    asio::ip::tcp::resolver m_resolver;
    asio::ip::tcp::socket m_socket;
    asio::steady_timer m_reconnectTimer;
    asio::steady_timer m_keepAliveTimer;
    Handlers m_handlers;

    std::string m_host;
    std::string m_port;
    std::string m_path;
    std::string m_secKey;

    asio::streambuf m_handshakeBuffer{16 * 1024};
    std::array<uint8_t, 16 * 1024> m_readBuffer{};
    std::vector<uint8_t> m_rxBuffer;
    std::vector<uint8_t> m_fragment;
    uint8_t m_fragmentOpcode = 0;
    std::deque<std::vector<uint8_t>> m_writeQueue;

    std::atomic<State> m_state{State::Idle};
    bool m_stopped = true;
    uint64_t m_generation = 0;
    std::chrono::milliseconds m_reconnectDelay{3000};
    std::chrono::steady_clock::time_point m_lastReceive;
    std::mt19937 m_random;
};
