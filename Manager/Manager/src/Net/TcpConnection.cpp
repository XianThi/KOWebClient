#include "Net/TcpConnection.h"
#include "Core/Logger.h"
#include "Core/SystemErrorText.h"
#include "Net/Crypto.h"
#include "Net/WsBridgeTransport.h"

namespace
{
const char* Socks5ReplyText(uint8_t code)
{
    switch (code)
    {
    case 0x01: return "genel SOCKS sunucu hatası";
    case 0x02: return "kurallar bağlantıya izin vermiyor";
    case 0x03: return "ağa ulaşılamıyor";
    case 0x04: return "hedefe ulaşılamıyor";
    case 0x05: return "hedef bağlantıyı reddetti";
    case 0x06: return "TTL süresi doldu";
    case 0x07: return "komut desteklenmiyor";
    case 0x08: return "adres tipi desteklenmiyor";
    }
    return "bilinmeyen hata";
}
const char* Socks4ReplyText(uint8_t code)
{
    switch (code)
    {
    case 0x5B: return "istek reddedildi veya başarısız";
    case 0x5C: return "istemcide identd çalışmıyor";
    case 0x5D: return "identd kullanıcı kimliğini doğrulamadı";
    }
    return "bilinmeyen hata";
}
} // namespace

TcpConnection::TcpConnection(Strand strand, std::unique_ptr<IPacketFramer> framer)
    : m_strand(strand)
    , m_resolver(strand)
    , m_socket(strand)
    , m_connectTimer(strand)
    , m_framer(framer ? std::move(framer) : std::make_unique<DefaultPacketFramer>())
{
}

TcpConnection::~TcpConnection() = default;

void TcpConnection::Connect(const std::string& host, uint16_t port, std::chrono::milliseconds timeout,
    const ProxyConfig& proxy, const TransportConfig& transport)
{
    asio::post(m_strand, [self = shared_from_this(), host, port, timeout, proxy, transport] {
        State expected = State::Idle;
        if (!self->m_state.compare_exchange_strong(expected, State::Connecting))
            return;

        self->m_targetHost = host;
        self->m_targetPort = port;
        self->m_proxy = proxy;
        self->m_transport = transport;
        self->m_lastErrorText.clear();
        self->m_connectTimer.expires_after(timeout);
        self->m_connectTimer.async_wait([self](const asio::error_code& ec) {
            if (!ec && self->m_state == State::Connecting)
                self->Shutdown(asio::error::timed_out);
        });

        if (transport.IsWebSocket())
        {
            auto ws = std::make_shared<WsBridgeTransport>(self->m_strand, transport);
            WsBridgeTransport::Handlers h;
            h.onConnected = [self]() {
                if (self->m_state == State::Connecting)
                    self->OnEstablished({});
            };
            h.onConnectFailed = [self](const std::string& reason) {
                if (self->m_state != State::Connecting)
                    return;
                self->m_lastErrorText = reason;
                LOG_WARN("WSS bağlantısı başarısız ({}:{}): {}", self->m_targetHost, self->m_targetPort, reason);
                self->Shutdown(asio::error::connection_refused);
            };
            h.onData = [self](std::vector<uint8_t> data) {
                if (self->m_state == State::Connected && !data.empty())
                    self->ProcessIncoming(data.data(), data.size());
            };
            h.onDisconnected = [self](const std::string& reason) {
                if (self->m_state != State::Connected)
                    return;
                self->m_lastErrorText = reason;
                LOG_INFO("WSS bağlantısı kapandı ({}:{}): {}", self->m_targetHost, self->m_targetPort, reason);
                self->Shutdown(asio::error::eof);
            };
            ws->SetHandlers(std::move(h));
            self->m_wsTransport = ws;
            ws->Connect(host, port, timeout, proxy);
            return;
        }

        // Proxy varsa önce proxy'ye bağlanılır, hedef adresi proxy çözer.
        const std::string& connectHost = proxy.Enabled() ? proxy.host : host;
        uint16_t connectPort = proxy.Enabled() ? proxy.port : port;

        self->m_resolver.async_resolve(connectHost, std::to_string(connectPort),
            [self](const asio::error_code& ec, asio::ip::tcp::resolver::results_type results) {
                if (self->m_state != State::Connecting)
                    return;
                if (ec)
                {
                    self->Shutdown(ec);
                    return;
                }

                asio::async_connect(self->m_socket, results,
                    [self](const asio::error_code& ec, const asio::ip::tcp::endpoint&) {
                        if (self->m_state != State::Connecting)
                            return;
                        if (ec)
                        {
                            if (self->m_proxy.Enabled())
                                LOG_WARN("Proxy'ye bağlanılamadı ({}): {}", self->m_proxy.ToString(), SystemErrorText(ec));
                            self->Shutdown(ec);
                            return;
                        }
                        self->OnTransportConnected();
                    });
            });
    });
}

void TcpConnection::OnTransportConnected()
{
    asio::error_code ignored;
    m_socket.set_option(asio::ip::tcp::no_delay(true), ignored);

    switch (m_proxy.Enabled() ? m_proxy.type : ProxyConfig::Type::None)
    {
    case ProxyConfig::Type::Socks5:
        Socks5Greeting();
        break;
    case ProxyConfig::Type::Http:
        HttpConnect();
        break;
    case ProxyConfig::Type::Socks4:
        Socks4Request();
        break;
    default:
        OnEstablished({});
        break;
    }
}

void TcpConnection::OnEstablished(const std::vector<uint8_t>& leftover)
{
    m_connectTimer.cancel();
    m_handshake.clear();
    m_state = State::Connected;

    if (m_handlers.onConnected)
        m_handlers.onConnected();

    if (m_state != State::Connected)
        return;
    if (!leftover.empty() && !ProcessIncoming(leftover.data(), leftover.size()))
        return;

    if (!m_wsTransport)
    {
        DoRead();
        if (!m_writeQueue.empty())
            DoWrite();
    }
}

bool TcpConnection::ProcessIncoming(const uint8_t* data, size_t size)
{
    m_bytesReceived += size;

    std::vector<Packet> packets;
    if (!m_framer->Decode(data, size, packets))
    {
        std::string reason = m_framer->LastError();
        LOG_WARN("Geçersiz paket alındı, bağlantı kapatılıyor{}", reason.empty() ? "" : ": " + reason);
        Shutdown(asio::error::invalid_argument);
        return false;
    }

    for (auto& packet : packets)
    {
        ++m_packetsReceived;
        if (m_handlers.onPacket)
            m_handlers.onPacket(packet);
        if (m_state != State::Connected)
            return false;
    }
    return true;
}

// ------------------------------------------------------------------------------------------------
// SOCKS5 (RFC 1928 / RFC 1929)
// ------------------------------------------------------------------------------------------------

void TcpConnection::Socks5Greeting()
{
    bool useAuth = !m_proxy.username.empty();
    m_handshake = useAuth ? std::vector<uint8_t>{0x05, 0x02, 0x00, 0x02} : std::vector<uint8_t>{0x05, 0x01, 0x00};

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(m_handshake), [self, useAuth](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("SOCKS5 karşılama gönderilemedi", ec);

        self->m_handshake.assign(2, 0);
        asio::async_read(self->m_socket, asio::buffer(self->m_handshake), [self, useAuth](const asio::error_code& ec, std::size_t) {
            if (self->m_state != State::Connecting)
                return;
            if (ec)
                return self->ProxyFail("SOCKS5 karşılama yanıtı okunamadı", ec);
            if (self->m_handshake[0] != 0x05)
                return self->ProxyFail("SOCKS5 sunucusu değil", asio::error::connection_refused);

            uint8_t method = self->m_handshake[1];
            if (method == 0x00)
                self->Socks5Request();
            else if (method == 0x02 && useAuth)
                self->Socks5Authenticate();
            else
                self->ProxyFail("SOCKS5 kimlik doğrulama yöntemi kabul edilmedi", asio::error::access_denied);
        });
    });
}

void TcpConnection::Socks5Authenticate()
{
    if (m_proxy.username.size() > 255 || m_proxy.password.size() > 255)
        return ProxyFail("SOCKS5 kullanıcı adı/şifre 255 karakteri aşamaz", asio::error::invalid_argument);

    m_handshake.clear();
    m_handshake.push_back(0x01);
    m_handshake.push_back(static_cast<uint8_t>(m_proxy.username.size()));
    m_handshake.insert(m_handshake.end(), m_proxy.username.begin(), m_proxy.username.end());
    m_handshake.push_back(static_cast<uint8_t>(m_proxy.password.size()));
    m_handshake.insert(m_handshake.end(), m_proxy.password.begin(), m_proxy.password.end());

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(m_handshake), [self](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("SOCKS5 kimlik bilgisi gönderilemedi", ec);

        self->m_handshake.assign(2, 0);
        asio::async_read(self->m_socket, asio::buffer(self->m_handshake), [self](const asio::error_code& ec, std::size_t) {
            if (self->m_state != State::Connecting)
                return;
            if (ec)
                return self->ProxyFail("SOCKS5 kimlik doğrulama yanıtı okunamadı", ec);
            if (self->m_handshake[1] != 0x00)
                return self->ProxyFail("SOCKS5 kullanıcı adı veya şifre hatalı", asio::error::access_denied);
            self->Socks5Request();
        });
    });
}

void TcpConnection::Socks5Request()
{
    m_handshake = {0x05, 0x01, 0x00};

    asio::error_code addressError;
    auto address = asio::ip::make_address(m_targetHost, addressError);
    if (!addressError && address.is_v4())
    {
        m_handshake.push_back(0x01);
        auto bytes = address.to_v4().to_bytes();
        m_handshake.insert(m_handshake.end(), bytes.begin(), bytes.end());
    }
    else if (!addressError && address.is_v6())
    {
        m_handshake.push_back(0x04);
        auto bytes = address.to_v6().to_bytes();
        m_handshake.insert(m_handshake.end(), bytes.begin(), bytes.end());
    }
    else
    {
        if (m_targetHost.size() > 255)
            return ProxyFail("Hedef adres çok uzun", asio::error::invalid_argument);
        m_handshake.push_back(0x03);
        m_handshake.push_back(static_cast<uint8_t>(m_targetHost.size()));
        m_handshake.insert(m_handshake.end(), m_targetHost.begin(), m_targetHost.end());
    }
    m_handshake.push_back(static_cast<uint8_t>(m_targetPort >> 8));
    m_handshake.push_back(static_cast<uint8_t>(m_targetPort & 0xFF));

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(m_handshake), [self](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("SOCKS5 bağlantı isteği gönderilemedi", ec);
        self->Socks5ReadReply();
    });
}

// ------------------------------------------------------------------------------------------------
// SOCKS4 / SOCKS4a
//   İstek: VN=4 | CD=1 (CONNECT) | DSTPORT (2) | DSTIP (4) | USERID | 00   [+ 4a: HOST | 00]
//   Yanıt: VN=0 | CD (5A = kabul) | port (2) | ip (4)
// Hedef IPv4 değilse SOCKS4a kullanılır (DSTIP = 0.0.0.1, adı proxy çözer). IPv6 desteklenmez.
// ------------------------------------------------------------------------------------------------

void TcpConnection::Socks4Request()
{
    if (m_proxy.username.size() > 255)
        return ProxyFail("SOCKS4 kullanıcı kimliği çok uzun", asio::error::invalid_argument);

    m_handshake = {0x04, 0x01, static_cast<uint8_t>(m_targetPort >> 8), static_cast<uint8_t>(m_targetPort & 0xFF)};

    asio::error_code addressError;
    auto address = asio::ip::make_address(m_targetHost, addressError);
    const bool ipv4 = !addressError && address.is_v4();
    if (!addressError && address.is_v6())
        return ProxyFail("SOCKS4 IPv6 hedefleri desteklemiyor", asio::error::address_family_not_supported);
    if (!ipv4 && m_targetHost.size() > 255)
        return ProxyFail("Hedef adres çok uzun", asio::error::invalid_argument);

    if (ipv4)
    {
        auto bytes = address.to_v4().to_bytes();
        m_handshake.insert(m_handshake.end(), bytes.begin(), bytes.end());
    }
    else
    {
        m_handshake.insert(m_handshake.end(), {0x00, 0x00, 0x00, 0x01}); // SOCKS4a işareti
    }
    m_handshake.insert(m_handshake.end(), m_proxy.username.begin(), m_proxy.username.end());
    m_handshake.push_back(0x00);
    if (!ipv4)
    {
        m_handshake.insert(m_handshake.end(), m_targetHost.begin(), m_targetHost.end());
        m_handshake.push_back(0x00);
    }

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(m_handshake), [self](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("SOCKS4 bağlantı isteği gönderilemedi", ec);

        self->m_handshake.assign(8, 0);
        asio::async_read(self->m_socket, asio::buffer(self->m_handshake), [self](const asio::error_code& ec, std::size_t) {
            if (self->m_state != State::Connecting)
                return;
            if (ec)
                return self->ProxyFail("SOCKS4 yanıtı okunamadı", ec);
            if (self->m_handshake[0] != 0x00)
                return self->ProxyFail("Geçersiz SOCKS4 yanıtı", asio::error::connection_refused);
            if (self->m_handshake[1] != 0x5A)
                return self->ProxyFail(std::string("SOCKS4 bağlantıyı reddetti: ") + Socks4ReplyText(self->m_handshake[1]), asio::error::connection_refused);
            self->OnEstablished({});
        });
    });
}

void TcpConnection::Socks5ReadReply()
{
    // VER REP RSV ATYP + (adres tipine göre) BND.ADDR + BND.PORT
    m_handshake.assign(5, 0);
    auto self = shared_from_this();
    asio::async_read(m_socket, asio::buffer(m_handshake), [self](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("SOCKS5 yanıtı okunamadı", ec);
        if (self->m_handshake[0] != 0x05)
            return self->ProxyFail("Geçersiz SOCKS5 yanıtı", asio::error::connection_refused);
        if (self->m_handshake[1] != 0x00)
            return self->ProxyFail(std::string("SOCKS5 bağlantıyı reddetti: ") + Socks5ReplyText(self->m_handshake[1]), asio::error::connection_refused);

        // 5. byte: IPv4 için adresin ilk byte'ı, domain için uzunluk.
        size_t remaining = 0;
        switch (self->m_handshake[3])
        {
        case 0x01: remaining = 4 - 1 + 2; break;
        case 0x04: remaining = 16 - 1 + 2; break;
        case 0x03: remaining = static_cast<size_t>(self->m_handshake[4]) + 2; break;
        default:
            return self->ProxyFail("SOCKS5 yanıtında bilinmeyen adres tipi", asio::error::connection_refused);
        }

        self->m_handshake.assign(remaining, 0);
        asio::async_read(self->m_socket, asio::buffer(self->m_handshake), [self](const asio::error_code& ec, std::size_t) {
            if (self->m_state != State::Connecting)
                return;
            if (ec)
                return self->ProxyFail("SOCKS5 yanıtı okunamadı", ec);
            self->OnEstablished({});
        });
    });
}

// ------------------------------------------------------------------------------------------------
// HTTP CONNECT
// ------------------------------------------------------------------------------------------------

void TcpConnection::HttpConnect()
{
    std::string target = m_targetHost.find(':') != std::string::npos
        ? std::format("[{}]:{}", m_targetHost, m_targetPort)
        : std::format("{}:{}", m_targetHost, m_targetPort);

    std::string request = std::format("CONNECT {0} HTTP/1.1\r\nHost: {0}\r\nProxy-Connection: Keep-Alive\r\n", target);
    if (!m_proxy.username.empty())
    {
        std::string credentials = m_proxy.username + ":" + m_proxy.password;
        request += "Proxy-Authorization: Basic " + Base64Encode(credentials.data(), credentials.size()) + "\r\n";
    }
    request += "\r\n";
    m_handshake.assign(request.begin(), request.end());

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(m_handshake), [self](const asio::error_code& ec, std::size_t) {
        if (self->m_state != State::Connecting)
            return;
        if (ec)
            return self->ProxyFail("HTTP CONNECT gönderilemedi", ec);

        asio::async_read_until(self->m_socket, self->m_httpBuffer, "\r\n\r\n",
            [self](const asio::error_code& ec, std::size_t headerSize) {
                if (self->m_state != State::Connecting)
                    return;
                if (ec)
                    return self->ProxyFail("HTTP proxy yanıtı okunamadı", ec);

                auto data = self->m_httpBuffer.data();
                std::string header(asio::buffers_begin(data), asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(headerSize));
                self->m_httpBuffer.consume(headerSize);

                std::string statusLine = header.substr(0, header.find("\r\n"));
                size_t space = statusLine.find(' ');
                if (space == std::string::npos || statusLine.compare(space + 1, 3, "200") != 0)
                {
                    bool authError = statusLine.find(" 407") != std::string::npos;
                    return self->ProxyFail("HTTP proxy bağlantıyı reddetti: " + statusLine,
                        authError ? asio::error::access_denied : asio::error::connection_refused);
                }

                // Başlıktan sonra gelmiş olabilecek oyun verisi.
                std::vector<uint8_t> leftover;
                if (self->m_httpBuffer.size() > 0)
                {
                    auto rest = self->m_httpBuffer.data();
                    leftover.assign(asio::buffers_begin(rest), asio::buffers_end(rest));
                    self->m_httpBuffer.consume(self->m_httpBuffer.size());
                }
                self->OnEstablished(leftover);
            });
    });
}

void TcpConnection::ProxyFail(const std::string& reason, const asio::error_code& ec)
{
    LOG_WARN("Proxy {} -> {}:{} : {} ({})", m_proxy.ToString(), m_targetHost, m_targetPort, reason, SystemErrorText(ec));
    Shutdown(ec);
}

// ------------------------------------------------------------------------------------------------

bool TcpConnection::Send(const Packet& packet)
{
    if (m_state != State::Connected)
        return false;

    // Framer (ileride şifreleme durumu tutabilir) yalnızca strand üzerinde kullanılır.
    asio::post(m_strand, [self = shared_from_this(), packet] {
        if (self->m_state != State::Connected)
            return;

        std::vector<uint8_t> bytes;
        try
        {
            self->m_framer->Encode(packet, bytes);
        }
        catch (const std::exception& ex)
        {
            LOG_ERROR("Paket kodlanamadı (opcode 0x{:02X}): {}", packet.GetOpcode(), ex.what());
            return;
        }
        ++self->m_packetsSent;
        self->Enqueue(std::move(bytes));
    });
    return true;
}

bool TcpConnection::SendRaw(std::vector<uint8_t> bytes)
{
    if (m_state != State::Connected)
        return false;

    asio::post(m_strand, [self = shared_from_this(), bytes = std::move(bytes)]() mutable {
        if (self->m_state == State::Connected)
            self->Enqueue(std::move(bytes));
    });
    return true;
}

void TcpConnection::Close()
{
    asio::post(m_strand, [self = shared_from_this()] {
        self->Shutdown(asio::error::operation_aborted);
    });
}

void TcpConnection::DoRead()
{
    m_socket.async_read_some(asio::buffer(m_readBuffer),
        [self = shared_from_this()](const asio::error_code& ec, std::size_t bytes) {
            if (self->m_state != State::Connected)
                return;
            if (ec)
            {
                self->Shutdown(ec);
                return;
            }

            if (self->ProcessIncoming(self->m_readBuffer.data(), bytes))
                self->DoRead();
        });
}

void TcpConnection::Enqueue(std::vector<uint8_t> bytes)
{
    if (m_wsTransport)
    {
        const size_t n = bytes.size();
        if (m_wsTransport->Send(bytes))
            m_bytesSent += n;
        else
            Shutdown(asio::error::broken_pipe);
        return;
    }
    bool idle = m_writeQueue.empty();
    m_writeQueue.push_back(std::move(bytes));
    if (idle && m_state == State::Connected)
        DoWrite();
}

void TcpConnection::DoWrite()
{
    asio::async_write(m_socket, asio::buffer(m_writeQueue.front()),
        [self = shared_from_this()](const asio::error_code& ec, std::size_t bytes) {
            if (self->m_state != State::Connected)
                return;
            if (ec)
            {
                self->Shutdown(ec);
                return;
            }

            self->m_bytesSent += bytes;
            self->m_writeQueue.pop_front();
            if (!self->m_writeQueue.empty())
                self->DoWrite();
        });
}

void TcpConnection::Shutdown(const asio::error_code& ec)
{
    State previous = m_state.exchange(State::Closed);
    if (previous == State::Closed)
        return;

    asio::error_code ignored;
    m_connectTimer.cancel();
    m_resolver.cancel();
    if (auto ws = std::move(m_wsTransport))
        ws->Close();
    m_socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    m_socket.close(ignored);
    m_writeQueue.clear();

    // Handler'ları yerel kopyaya alıp üyeleri temizliyoruz; böylece holder ile döngüsel referans kalmaz.
    Handlers handlers = std::move(m_handlers);
    m_handlers = {};

    if (previous == State::Connected && handlers.onDisconnected)
        handlers.onDisconnected(ec);
    else if (previous == State::Connecting && handlers.onConnectFailed)
        handlers.onConnectFailed(ec);
}
