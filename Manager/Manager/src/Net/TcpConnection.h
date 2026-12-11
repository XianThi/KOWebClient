#pragma once

#include "Net/AsioCommon.h"
#include "Net/Packet.h"
#include "Net/ProxyConfig.h"
#include "Net/TransportConfig.h"

class WsBridgeTransport;

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <string>

// Tek kullanımlık, asenkron TCP istemci bağlantısı. İsteğe bağlı olarak SOCKS5 / HTTP CONNECT proxy üzerinden bağlanır.
// Tüm callback'ler verilen strand üzerinde çalışır. Public metodlar thread-safe'tir.
class TcpConnection : public std::enable_shared_from_this<TcpConnection>
{
public:
    struct Handlers
    {
        std::function<void()> onConnected;
        std::function<void(const asio::error_code&)> onConnectFailed;
        std::function<void(Packet&)> onPacket;
        std::function<void(const asio::error_code&)> onDisconnected;
    };

    enum class State : uint8_t
    {
        Idle,
        Connecting,  // DNS, TCP bağlantısı ve (varsa) proxy el sıkışması
        Connected,
        Closed,
    };

    TcpConnection(Strand strand, std::unique_ptr<IPacketFramer> framer);
    ~TcpConnection();

    // Connect'ten önce çağrılmalı.
    void SetHandlers(Handlers handlers) { m_handlers = std::move(handlers); }

    // Zaman aşımı proxy veya WebSocket el sıkışmasını da kapsar.
    void Connect(const std::string& host, uint16_t port, std::chrono::milliseconds timeout,
        const ProxyConfig& proxy = {}, const TransportConfig& transport = {});
    bool Send(const Packet& packet);
    bool SendRaw(std::vector<uint8_t> bytes);
    void Close();

    State GetState() const { return m_state; }
    bool IsConnected() const { return m_state == State::Connected; }
    const std::string& LastErrorText() const { return m_lastErrorText; }

    uint64_t BytesSent() const { return m_bytesSent; }
    uint64_t BytesReceived() const { return m_bytesReceived; }
    uint64_t PacketsSent() const { return m_packetsSent; }
    uint64_t PacketsReceived() const { return m_packetsReceived; }

private:
    void OnTransportConnected();
    void OnEstablished(const std::vector<uint8_t>& leftover);
    bool ProcessIncoming(const uint8_t* data, size_t size);

    // Proxy el sıkışmaları
    void Socks5Greeting();
    void Socks5Authenticate();
    void Socks5Request();
    void Socks5ReadReply();
    void Socks4Request();
    void HttpConnect();
    void ProxyFail(const std::string& reason, const asio::error_code& ec);

    void DoRead();
    void Enqueue(std::vector<uint8_t> bytes);
    void DoWrite();
    void Shutdown(const asio::error_code& ec);

    Strand m_strand;
    asio::ip::tcp::resolver m_resolver;
    asio::ip::tcp::socket m_socket;
    asio::steady_timer m_connectTimer;
    std::unique_ptr<IPacketFramer> m_framer;
    Handlers m_handlers;

    std::string m_targetHost;
    uint16_t m_targetPort = 0;
    ProxyConfig m_proxy;
    TransportConfig m_transport;
    std::shared_ptr<WsBridgeTransport> m_wsTransport;
    std::string m_lastErrorText;
    std::vector<uint8_t> m_handshake;
    asio::streambuf m_httpBuffer{16 * 1024};

    std::array<uint8_t, 16 * 1024> m_readBuffer{};
    std::deque<std::vector<uint8_t>> m_writeQueue;

    std::atomic<State> m_state{State::Idle};
    std::atomic<uint64_t> m_bytesSent{0};
    std::atomic<uint64_t> m_bytesReceived{0};
    std::atomic<uint64_t> m_packetsSent{0};
    std::atomic<uint64_t> m_packetsReceived{0};
};
