#pragma once

#include "Net/AsioCommon.h"
#include "Net/X3Connection.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct X3Config
{
    std::string host = "78.105.176.72"; // IP adresi (isim çözümlenmez)
    uint16_t port = 49000;
    int32_t version = 1;
};

struct X3Response
{
    uint32_t requestId = 0;
    uint64_t sessionId = 0;
    uint64_t requestContext = 0;
    Bytes input;
    Bytes response;
};

// Karakter başına bir X3 bağlantısı (ManagerApp X3Socket'ten aktarıldı). GUID, oyun girişinde gönderilen HWID'dir.
//
//  Bağlan -> HandshakeRequest -> HandshakeResponse(version, GUID) -> GuidUnique(GUID) + HandshakeAccepted = onaylı
//  GuidRegenerate: 1 = GUID başka bir aktif bağlantıda, 2 = geçersiz GUID
//  Onaydan sonra 30 sn'de bir Ping, 300 sn'lik alım süresi. Bağlantı hatasında 5 sn sonra sınırsız yeniden dener.
//
// GUID kipi:
//  - Sabit (Start(guid)): hesabın HWID'i önerilir. Reddedilirse yeni GUID üretilmez; onRejected çağrılır ve istemci durur.
//  - Otomatik (Start("")): ManagerApp gibi rastgele GUID üretilir, reddedilince ve onaysız her yeniden denemede yenisi önerilir.
//
// Tüm işler verilen strand üzerinde çalışır (karakterin strand'i); ayrı thread açılmaz.
// Start/Stop/SendRequest strand üzerinden çağrılmalıdır; Approved/Generation/Guid/LastError her thread'den okunabilir.
class X3Client : public std::enable_shared_from_this<X3Client>
{
public:
    struct Handlers
    {
        std::function<void(uint64_t generation, const std::string& guid)> onApproved;
        std::function<void(const std::string& reason)> onRejected;                   // yalnızca sabit GUID kipinde
        std::function<void(const std::string& reason, bool wasApproved)> onDisconnected; // ardından yeniden denenir
        std::function<void(const X3Response&)> onResponse;
    };

    X3Client(Strand strand, X3Config config, std::string label);
    ~X3Client();

    void SetHandlers(Handlers handlers) { m_handlers = std::move(handlers); }

    void Start(const std::string& guid = {});
    void Stop();

    bool Approved() const { return m_approved; }
    uint64_t Generation() const { return m_activeGeneration; }
    std::string Guid() const;
    std::string LastError() const;

    // Onaylı oturumda X3 köprüsüne istek gönderir; 0: gönderilemedi.
    uint32_t SendRequest(const void* input, uint32_t size, uint64_t context);

    static std::string GenerateGuid();

private:
    enum class State { Connecting, WaitingRequest, WaitingAccepted, Active, RetryWait, Stopped };

    bool Current(uint64_t attempt) const;
    void Connect();
    void OnPacket(uint64_t attempt, X3PacketType type, const Bytes& body);
    void SendIdentity();
    void OnResponse(uint64_t attempt, X3PacketType type, const Bytes& body);
    void SchedulePing(uint64_t attempt);
    void SendPing();
    void Fail(uint64_t attempt, const std::string& reason);
    void Reject(uint64_t attempt, const std::string& reason);
    void SetError(const std::string& error);

    Strand m_strand;
    X3Config m_config;
    std::string m_label;
    Handlers m_handlers;

    std::shared_ptr<X3Connection> m_connection;
    asio::steady_timer m_connectTimer;
    asio::steady_timer m_pingTimer;
    asio::steady_timer m_retryTimer;

    bool m_fixedGuid = false;
    mutable std::mutex m_guidMutex;
    std::string m_guid;
    bool m_guidConfirmed = false;

    State m_state = State::Stopped;
    bool m_stopping = true;
    uint64_t m_attempt = 0;
    uint32_t m_nextPing = 0;
    std::optional<uint32_t> m_pendingPing;
    uint32_t m_firstSentRequest = 0, m_lastSentRequest = 0;
    size_t m_queuedSends = 0;
    uint32_t m_nextRequest = 0;
    uint64_t m_remoteSession = 0;

    std::atomic<bool> m_approved{false};
    std::atomic<uint64_t> m_activeGeneration{0};
    mutable std::mutex m_errorMutex;
    std::string m_error;
};
