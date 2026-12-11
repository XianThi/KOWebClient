#include "Net/X3Client.h"
#include "Core/Logger.h"

#include <cstdio>
#include <random>

std::string X3Client::GenerateGuid()
{
    static constexpr char hex[] = "0123456789abcdef";
    std::random_device random;
    std::string guid;
    guid.reserve(X3Protocol::GuidLength);
    // 8-4-4-16 gruplarında 32 hex + 3 tire: 35 bayt
    for (int i = 0; i < 32; ++i)
    {
        if (i == 8 || i == 12 || i == 16)
            guid += '-';
        guid += hex[random() & 15U];
    }
    return guid;
}

X3Client::X3Client(Strand strand, X3Config config, std::string label)
    : m_strand(strand)
    , m_config(std::move(config))
    , m_label(std::move(label))
    , m_connectTimer(strand)
    , m_pingTimer(strand)
    , m_retryTimer(strand)
{
}

X3Client::~X3Client()
{
    if (m_connection)
        m_connection->Close("");
}

std::string X3Client::Guid() const
{
    std::lock_guard lock(m_guidMutex);
    return m_guid;
}

std::string X3Client::LastError() const
{
    std::lock_guard lock(m_errorMutex);
    return m_error;
}

void X3Client::SetError(const std::string& error)
{
    std::lock_guard lock(m_errorMutex);
    m_error = error;
}

bool X3Client::Current(uint64_t attempt) const
{
    return !m_stopping && attempt == m_attempt && m_state != State::RetryWait && m_state != State::Stopped;
}

void X3Client::Start(const std::string& guid)
{
    if (!m_stopping)
        throw std::logic_error("X3 istemcisi zaten başlatıldı");

    asio::error_code ec;
    asio::ip::make_address(m_config.host, ec);
    if (ec || !m_config.port)
        throw std::invalid_argument("X3: geçerli bir IP ve sıfırdan farklı port gerekli");

    m_fixedGuid = !guid.empty();
    {
        std::lock_guard lock(m_guidMutex);
        if (m_fixedGuid)
            m_guid = guid;
        else if (m_guid.empty())
            m_guid = GenerateGuid();
    }
    m_stopping = false;
    SetError("");
    Connect();
}

void X3Client::Stop()
{
    if (m_stopping)
        return;
    m_stopping = true;
    m_state = State::Stopped;
    m_approved = false;
    m_retryTimer.cancel();
    m_connectTimer.cancel();
    m_pingTimer.cancel();
    if (m_connection)
        m_connection->Close("");
}

void X3Client::Connect()
{
    if (m_stopping)
        return;
    m_state = State::Connecting;
    const uint64_t attempt = ++m_attempt;
    m_pendingPing.reset();
    m_nextPing = 0;
    m_remoteSession = 0;
    m_firstSentRequest = m_lastSentRequest = 0;
    m_guidConfirmed = false;

    // Kapanan bağlantı tekrar kullanılamaz; her deneme kendi soketini açar.
    m_connection = std::make_shared<X3Connection>(m_strand);
    auto connection = m_connection;
    asio::error_code ec;
    const auto address = asio::ip::make_address(m_config.host, ec);
    if (ec)
    {
        Fail(attempt, "geçersiz sunucu IP'si: " + SystemErrorText(ec));
        return;
    }

    std::weak_ptr<X3Client> weak = weak_from_this();
    m_connectTimer.expires_after(std::chrono::seconds(10));
    m_connectTimer.async_wait([weak, attempt](const asio::error_code& error) {
        auto self = weak.lock();
        if (self && !error && self->Current(attempt) && self->m_state == State::Connecting)
            self->Fail(attempt, "bağlantı zaman aşımı");
    });

    connection->Socket().async_connect(asio::ip::tcp::endpoint(address, m_config.port),
        [weak, attempt, connection](const asio::error_code& error) {
            auto self = weak.lock();
            if (!self || !self->Current(attempt) || self->m_state != State::Connecting)
                return;
            self->m_connectTimer.cancel();
            if (error)
            {
                self->Fail(attempt, "bağlantı: " + SystemErrorText(error));
                return;
            }
            self->m_state = State::WaitingRequest;
            connection->Start(
                [weak, attempt](X3PacketType type, const Bytes& body) {
                    if (auto s = weak.lock(); s && s->Current(attempt))
                        s->OnPacket(attempt, type, body);
                },
                [weak, attempt](const std::string& reason) {
                    if (auto s = weak.lock())
                        s->Fail(attempt, reason);
                },
                std::chrono::seconds(10)); // el sıkışma süresi
        });
}

void X3Client::OnPacket(uint64_t attempt, X3PacketType type, const Bytes& body)
{
    if (m_state == State::WaitingRequest && type == X3PacketType::HandshakeRequest)
    {
        m_state = State::WaitingAccepted;
        SendIdentity();
    }
    else if (m_state == State::WaitingAccepted && type == X3PacketType::GuidRegenerate)
    {
        const uint32_t reason = X3Protocol::Get32(body.data());
        if (reason != 1 && reason != 2)
        {
            Fail(attempt, "bilinmeyen GUID yenileme nedeni");
            return;
        }
        const char* text = reason == 1 ? "aynı HWID başka bir aktif bağlantıda" : "geçersiz HWID";
        LOG_WARN("[{}] X3 GUID reddedildi: {}", m_label, text);
        if (m_fixedGuid)
        {
            Reject(attempt, text);
            return;
        }
        const std::string replacement = GenerateGuid();
        {
            std::lock_guard lock(m_guidMutex);
            m_guid = replacement;
        }
        m_guidConfirmed = false;
        LOG_INFO("[{}] X3 yeni GUID: {}", m_label, replacement);
        SendIdentity();
    }
    else if (m_state == State::WaitingAccepted && type == X3PacketType::GuidUnique)
    {
        const std::string accepted(body.begin(), body.end());
        if (accepted != Guid() || !X3Protocol::ValidGuid(accepted))
        {
            Fail(attempt, "GUID onayı önerilen GUID ile eşleşmiyor");
            return;
        }
        m_guidConfirmed = true;
        LOG_INFO("[{}] X3 GUID onaylandı: {}", m_label, accepted);
    }
    else if (m_state == State::WaitingAccepted && type == X3PacketType::HandshakeAccepted && m_guidConfirmed)
    {
        m_state = State::Active;
        m_activeGeneration = attempt;
        m_approved = true;
        SetError("");
        m_connection->SetTimeout(std::chrono::seconds(300));
        SchedulePing(attempt);
        if (m_handlers.onApproved)
            m_handlers.onApproved(attempt, Guid());
    }
    else if (m_state == State::Active && (type == X3PacketType::Response || type == X3PacketType::RequestError))
    {
        OnResponse(attempt, type, body);
    }
    else if (m_state == State::Active && type == X3PacketType::Ping)
    {
        m_connection->Send(X3PacketType::Pong, body);
    }
    else if (m_state == State::Active && type == X3PacketType::Pong && m_pendingPing && X3Protocol::Get32(body.data()) == *m_pendingPing)
    {
        m_pendingPing.reset();
    }
    else
    {
        Fail(attempt, "beklenmeyen paket, el sıkışma durumu veya pong");
    }
}

void X3Client::SendIdentity()
{
    const std::string guid = Guid();
    LOG_INFO("[{}] X3 GUID kontrolü: {} version={}", m_label, guid, m_config.version);
    m_connection->Send(X3PacketType::HandshakeResponse, X3Protocol::Handshake(m_config.version, guid));
}

uint32_t X3Client::SendRequest(const void* input, uint32_t size, uint64_t context)
{
    if (!input || !size || size > X3Protocol::MaxBridgeBuffer || !m_approved || m_state != State::Active)
        return 0;
    if (m_queuedSends >= 32 || m_nextRequest == UINT32_MAX)
        return 0;

    const uint32_t id = ++m_nextRequest;
    Bytes body(12 + size);
    std::memcpy(body.data() + 12, input, size);
    X3Protocol::Put32(body.data(), id);
    X3Protocol::Put64(body.data() + 4, context);

    if (!m_firstSentRequest)
        m_firstSentRequest = id;
    m_lastSentRequest = id;
    ++m_queuedSends;
    std::weak_ptr<X3Client> weak = weak_from_this();
    m_connection->Send(X3PacketType::Request, body, [weak] {
        if (auto self = weak.lock())
            --self->m_queuedSends;
    });
    return id;
}

void X3Client::OnResponse(uint64_t attempt, X3PacketType type, const Bytes& body)
{
    const uint32_t id = X3Protocol::Get32(body.data());
    const uint64_t context = X3Protocol::Get64(body.data() + 4);
    // Bir istek hiç yanıt üretmeyebilir veya birden fazla yanıt üretebilir; ikisi de geçerlidir.
    if (!m_firstSentRequest || id < m_firstSentRequest || id > m_lastSentRequest)
    {
        Fail(attempt, "yanıt bu bağlantının isteklerine ait değil");
        return;
    }
    if (type == X3PacketType::RequestError)
    {
        LOG_WARN("[{}] X3 request={} hata=0x{:08X}", m_label, id, X3Protocol::Get32(body.data() + 12));
        return;
    }

    const uint64_t sessionId = X3Protocol::Get64(body.data() + 12);
    const uint32_t inputSize = X3Protocol::Get32(body.data() + 20);
    const uint32_t responseSize = X3Protocol::Get32(body.data() + 24);
    if (!sessionId || (m_remoteSession && m_remoteSession != sessionId)
        || inputSize > X3Protocol::MaxBridgeBuffer || responseSize > X3Protocol::MaxBridgeBuffer
        || body.size() != 28 + size_t(inputSize) + responseSize)
    {
        Fail(attempt, "yanıt oturumu, uzunluğu veya giriş kopyası geçersiz");
        return;
    }
    m_remoteSession = sessionId;

    const uint8_t* inputCopy = body.data() + 28;
    const uint8_t* response = inputCopy + inputSize;
    X3Response event;
    event.requestId = id;
    event.sessionId = sessionId;
    event.requestContext = context;
    event.input.assign(inputCopy, inputCopy + inputSize);
    event.response.assign(response, response + responseSize);
    if (m_handlers.onResponse)
        m_handlers.onResponse(event);
}

void X3Client::SchedulePing(uint64_t attempt)
{
    std::weak_ptr<X3Client> weak = weak_from_this();
    m_pingTimer.expires_after(std::chrono::seconds(30));
    m_pingTimer.async_wait([weak, attempt](const asio::error_code& ec) {
        auto self = weak.lock();
        if (!self || ec || !self->Current(attempt) || self->m_state != State::Active)
            return;
        self->SendPing();
        if (self->Current(attempt) && self->m_state == State::Active)
            self->SchedulePing(attempt);
    });
}

void X3Client::SendPing()
{
    if (m_pendingPing)
        return;
    m_pendingPing = ++m_nextPing;
    m_connection->Send(X3PacketType::Ping, X3Protocol::Number(*m_pendingPing));
}

void X3Client::Reject(uint64_t attempt, const std::string& reason)
{
    if (!Current(attempt))
        return;
    SetError("HWID reddedildi: " + reason);
    Stop();
    if (m_handlers.onRejected)
        m_handlers.onRejected(reason);
}

void X3Client::Fail(uint64_t attempt, const std::string& reason)
{
    if (!Current(attempt))
        return;
    const bool wasActive = m_state == State::Active;
    // Close bu fonksiyonu tekrar çağırmadan önce denemeyi geçersiz kıl.
    m_state = State::RetryWait;
    m_approved = false;
    if (!reason.empty())
        SetError(reason);
    m_connectTimer.cancel();
    m_pingTimer.cancel();
    m_connection->Close(reason);
    m_pendingPing.reset();

    // Otomatik kipte onaylanmamış her yeni deneme başka bir rastgele kimlik önerir.
    if (!wasActive && !m_fixedGuid)
    {
        const std::string replacement = GenerateGuid();
        std::lock_guard lock(m_guidMutex);
        m_guid = replacement;
    }
    LOG_INFO("[{}] X3 bağlantısı bekleniyor: {} (5 sn sonra tekrar)", m_label, reason);

    if (m_handlers.onDisconnected)
        m_handlers.onDisconnected(reason, wasActive);
    if (m_stopping) // işleyici istemciyi durdurduysa yeniden deneme
        return;

    std::weak_ptr<X3Client> weak = weak_from_this();
    m_retryTimer.expires_after(std::chrono::seconds(5));
    m_retryTimer.async_wait([weak, attempt](const asio::error_code& ec) {
        auto self = weak.lock();
        if (self && !ec && !self->m_stopping && attempt == self->m_attempt && self->m_state == State::RetryWait)
            self->Connect();
    });
}
