#pragma once

#include "Core/ThreadPool.h"
#include "Net/AsioCommon.h"
#include "Net/Packet.h"
#include "Net/TcpConnection.h"

#include <chrono>
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

// Bir veya birden fazla TCP soketini "slot" bazında yöneten temel sınıf.
// Türetilen sınıflar (ör. PlayerCharacter) slot id'lerini kendisi tanımlar ve virtual callback'leri override eder.
// Tüm callback'ler holder'a ait tek bir strand üzerinde, sırayla çalışır.
// Not: Nesne mutlaka std::shared_ptr ile oluşturulmalıdır (std::make_shared).
class SocketHolder : public std::enable_shared_from_this<SocketHolder>
{
public:
    using SlotId = uint32_t;

    struct SocketInfo
    {
        bool connected = false;
        std::string host;
        uint16_t port = 0;
        std::string proxy;  // "socks5://ip:port" (şifresiz), proxy yoksa boş
        uint64_t bytesSent = 0;
        uint64_t bytesReceived = 0;
        uint64_t packetsSent = 0;
        uint64_t packetsReceived = 0;
    };

    SocketHolder(asio::io_context& io, std::string name);
    virtual ~SocketHolder();

    SocketHolder(const SocketHolder&) = delete;
    SocketHolder& operator=(const SocketHolder&) = delete;

    const std::string& GetName() const { return m_name; }
    Strand& GetStrand() { return m_strand; }

    void SetConnectTimeout(std::chrono::milliseconds timeout) { m_connectTimeout = timeout; }
    void CloseAllSockets();

    // Engelleyen işler (HTTP, dosya, ağır hesap) için iş havuzu. Verilmezse RunBlocking işi strand'de çalıştırır.
    void SetWorkPool(ThreadPool* pool) { m_workPool = pool; }

    // work iş havuzunda çalışır (holder strand'ini bekletmez), ardından done holder strand'inde çalışır.
    // Holder bu sırada silinirse done çağrılmaz.
    void RunBlocking(std::string label, std::function<void()> work, std::function<void()> done = {});

protected:
    // Slot'a yeni bağlantı açar; slot'ta önceki bağlantı varsa kapatılır.
    // timeout verilmezse SetConnectTimeout değeri kullanılır.
    void OpenSocket(SlotId slot, const std::string& host, uint16_t port, const ProxyConfig& proxy = {},
        std::optional<std::chrono::milliseconds> timeout = std::nullopt, const TransportConfig& transport = {});
    bool SendTo(SlotId slot, const Packet& packet);
    bool SendRawTo(SlotId slot, std::vector<uint8_t> bytes);
    void CloseSocket(SlotId slot);
    bool IsSocketConnected(SlotId slot) const;
    SocketInfo GetSocketInfo(SlotId slot) const;

    // Slot başına paket çerçeveleyici. Şifreleme/farklı header için override edin.
    virtual std::unique_ptr<IPacketFramer> CreateFramer(SlotId slot);

    virtual void OnSocketConnected(SlotId /*slot*/) {}
    virtual void OnSocketConnectFailed(SlotId /*slot*/, const asio::error_code& /*ec*/) {}
    virtual void OnSocketPacket(SlotId /*slot*/, Packet& /*packet*/) {}
    virtual void OnSocketDisconnected(SlotId /*slot*/, const asio::error_code& /*ec*/) {}

private:
    struct Slot
    {
        std::shared_ptr<TcpConnection> connection;
        std::string host;
        uint16_t port = 0;
        std::string proxy;
    };

    bool IsCurrent(SlotId slot, const TcpConnection* connection) const;
    std::shared_ptr<TcpConnection> GetConnection(SlotId slot) const;

    Strand m_strand;
    std::string m_name;
    std::atomic<ThreadPool*> m_workPool{nullptr};
    std::chrono::milliseconds m_connectTimeout{10000};

    mutable std::mutex m_slotMutex;
    std::unordered_map<SlotId, Slot> m_slots;
};
