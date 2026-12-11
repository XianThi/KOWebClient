#include "Net/WebSocketClient.h"
#include "Core/SystemErrorText.h"
#include "Net/Crypto.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace
{
    constexpr uint8_t kOpContinuation = 0x0;
    constexpr uint8_t kOpText = 0x1;
    constexpr uint8_t kOpBinary = 0x2;
    constexpr uint8_t kOpClose = 0x8;
    constexpr uint8_t kOpPing = 0x9;
    constexpr uint8_t kOpPong = 0xA;

    constexpr size_t kMaxMessageSize = 16 * 1024 * 1024;
    constexpr auto kHandshakeTimeout = std::chrono::seconds(10);
    constexpr auto kPingInterval = std::chrono::seconds(15);
    constexpr auto kReceiveTimeout = std::chrono::seconds(45);
    const char *kWebSocketGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string GenerateRandomUserAgent()
    {
        static thread_local std::mt19937 rng{std::random_device{}()};
        auto pickIdx = [&](size_t n)
        {
            return std::uniform_int_distribution<size_t>(0, n - 1)(rng);
        };

        // --- Platform token'ları ---
        static const std::array<std::string_view, 4> kWindows = {
            "Windows NT 10.0; Win64; x64",
            "Windows NT 10.0; WOW64",
            "Windows NT 10.0",
            "Windows NT 6.3; Win64; x64",
        };
        static const std::array<std::string_view, 6> kMac = {
            "Macintosh; Intel Mac OS X 10_15_7",
            "Macintosh; Intel Mac OS X 11_7_10",
            "Macintosh; Intel Mac OS X 12_7_6",
            "Macintosh; Intel Mac OS X 13_6_6",
            "Macintosh; Intel Mac OS X 14_6_1",
            "Macintosh; Intel Mac OS X 15_1_1",
        };
        static const std::array<std::string_view, 4> kLinux = {
            "X11; Linux x86_64",
            "X11; Ubuntu; Linux x86_64",
            "X11; Fedora; Linux x86_64",
            "X11; Debian; Linux x86_64",
        };

        // Tüm platformları tek listede topla
        static const std::array<std::string_view, 14> kAllPlatforms = {
            kWindows[0],
            kWindows[1],
            kWindows[2],
            kWindows[3],
            kMac[0],
            kMac[1],
            kMac[2],
            kMac[3],
            kMac[4],
            kMac[5],
            kLinux[0],
            kLinux[1],
            kLinux[2],
            kLinux[3],
        };

        // --- Sürümler ---
        static const std::array<int, 12> kChromeMajor = {
            120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131};
        static const std::array<int, 8> kFirefoxMajor = {
            120, 121, 122, 123, 124, 125, 126, 127};
        static const std::array<std::string_view, 8> kSafariVersion = {
            "17.0", "17.1", "17.2", "17.3", "17.4", "17.5", "18.0", "18.1"};

        // Rastgele build numarası (Chrome/Edge için)
        auto randomBuild = [&]()
        {
            int minor = std::uniform_int_distribution<int>(0, 99)(rng);
            int build = std::uniform_int_distribution<int>(6000, 6999)(rng);
            int patch = std::uniform_int_distribution<int>(0, 299)(rng);
            return std::format("{}.{}.{}.{}", 0, minor, build, patch); // major sonra eklenecek
        };

        // --- Tarayıcı seçimi (Chrome daha yaygın) ---
        enum class Browser
        {
            Chrome,
            Edge,
            Firefox,
            Safari
        };
        static const std::array<Browser, 4> kBrowserPool = {
            Browser::Chrome, Browser::Edge, Browser::Firefox, Browser::Safari};
        Browser browser = kBrowserPool[pickIdx(kBrowserPool.size())];
        std::string_view platform = kAllPlatforms[pickIdx(kAllPlatforms.size())];

        switch (browser)
        {
        case Browser::Chrome:
        {
            int major = kChromeMajor[pickIdx(kChromeMajor.size())];
            int minor = std::uniform_int_distribution<int>(0, 99)(rng);
            int build = std::uniform_int_distribution<int>(6000, 6999)(rng);
            int patch = std::uniform_int_distribution<int>(0, 299)(rng);
            return std::format(
                "Mozilla/5.0 ({}) AppleWebKit/537.36 (KHTML, like Gecko) "
                "Chrome/{}.{}.{}.{} Safari/537.36",
                platform, major, minor, build, patch);
        }
        case Browser::Edge:
        {
            int major = kChromeMajor[pickIdx(kChromeMajor.size())];
            int minor = std::uniform_int_distribution<int>(0, 99)(rng);
            int build = std::uniform_int_distribution<int>(6000, 6999)(rng);
            int patch = std::uniform_int_distribution<int>(0, 299)(rng);
            return std::format(
                "Mozilla/5.0 ({}) AppleWebKit/537.36 (KHTML, like Gecko) "
                "Chrome/{}.{}.{}.{} Safari/537.36 Edg/{}.{}.{}.{}",
                platform, major, minor, build, patch, major, minor, build, patch);
        }
        case Browser::Firefox:
        {
            int major = kFirefoxMajor[pickIdx(kFirefoxMajor.size())];
            return std::format(
                "Mozilla/5.0 ({}; rv:{}.0) Gecko/20100101 Firefox/{}.0",
                platform, major, major);
        }
        case Browser::Safari:
        {
            // Safari sadece macOS'ta
            std::string_view macPlatform = kMac[pickIdx(kMac.size())];
            std::string_view ver = kSafariVersion[pickIdx(kSafariVersion.size())];
            return std::format(
                "Mozilla/5.0 ({}) AppleWebKit/605.1.15 (KHTML, like Gecko) "
                "Version/{} Safari/605.1.15",
                macPlatform, ver);
        }
        }
        return "Mozilla/5.0";
    }
    std::string ToLower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c)
                       { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    std::string Trim(const std::string &text)
    {
        size_t begin = text.find_first_not_of(" \t");
        size_t end = text.find_last_not_of(" \t\r\n");
        return begin == std::string::npos ? std::string() : text.substr(begin, end - begin + 1);
    }
} // namespace

WebSocketClient::WebSocketClient(asio::io_context &io)
    : m_strand(asio::make_strand(io)), m_resolver(m_strand), m_socket(m_strand), m_reconnectTimer(m_strand), m_keepAliveTimer(m_strand), m_random(std::random_device{}())
{
}

bool WebSocketClient::Start(const std::string &url, std::string *error)
{
    // ws://host[:port][/path]
    const std::string scheme = "ws://";
    if (url.rfind(scheme, 0) != 0)
    {
        if (error)
            *error = "Yalnızca ws:// adresleri destekleniyor: " + url;
        return false;
    }

    std::string rest = url.substr(scheme.size());
    size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string path = slash == std::string::npos ? "/" : rest.substr(slash);

    std::string host = authority;
    std::string port = "80";
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos)
    {
        host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
    }

    if (host.empty() || port.empty())
    {
        if (error)
            *error = "Geçersiz WebSocket adresi: " + url;
        return false;
    }

    asio::post(m_strand, [self = shared_from_this(), host, port, path]
               {
        self->m_host = host;
        self->m_port = port;
        self->m_path = path;
        self->m_stopped = false;
        if (self->m_state == State::Idle || self->m_state == State::Closed)
            self->DoConnect(); });
    return true;
}

void WebSocketClient::Stop()
{
    asio::post(m_strand, [self = shared_from_this()]
               {
        self->m_stopped = true;
        self->m_reconnectTimer.cancel();
        self->Fail("istemci durduruldu"); });
}

bool WebSocketClient::SendText(std::string text)
{
    if (m_state != State::Open)
        return false;

    asio::post(m_strand, [self = shared_from_this(), text = std::move(text)]
               {
        if (self->m_state == State::Open)
            self->SendFrame(kOpText, text.data(), text.size()); });
    return true;
}

void WebSocketClient::DoConnect()
{
    uint64_t generation = ++m_generation;
    m_state = State::Connecting;
    m_rxBuffer.clear();
    m_fragment.clear();
    m_writeQueue.clear();
    m_handshakeBuffer.consume(m_handshakeBuffer.size());

    auto self = shared_from_this();

    m_keepAliveTimer.expires_after(kHandshakeTimeout);
    m_keepAliveTimer.async_wait([self, generation](const asio::error_code &ec)
                                {
        if (ec || generation != self->m_generation)
            return;
        if (self->m_state != State::Open)
            self->Fail("bağlantı zaman aşımı"); });

    m_resolver.async_resolve(m_host, m_port,
                             [self, generation](const asio::error_code &ec, asio::ip::tcp::resolver::results_type results)
                             {
                                 if (generation != self->m_generation)
                                     return;
                                 if (ec)
                                 {
                                     self->Fail("adres çözümlenemedi: " + SystemErrorText(ec));
                                     return;
                                 }

                                 asio::async_connect(self->m_socket, results,
                                                     [self, generation](const asio::error_code &ec, const asio::ip::tcp::endpoint &)
                                                     {
                                                         if (generation != self->m_generation)
                                                             return;
                                                         if (ec)
                                                         {
                                                             self->Fail("bağlanılamadı: " + SystemErrorText(ec));
                                                             return;
                                                         }

                                                         asio::error_code ignored;
                                                         self->m_socket.set_option(asio::ip::tcp::no_delay(true), ignored);
                                                         self->DoHandshake(generation);
                                                     });
                             });
}

void WebSocketClient::DoHandshake(uint64_t generation)
{
    m_state = State::Handshaking;

    std::array<uint8_t, 16> nonce{};
    for (auto &b : nonce)
        b = static_cast<uint8_t>(m_random());
    m_secKey = Base64Encode(nonce.data(), nonce.size());
    std::string userAgent = GenerateRandomUserAgent();
    std::string hostHeader = (m_port == "80") ? m_host : m_host + ":" + m_port;
    auto request = std::make_shared<std::string>(std::format(
        "GET {} HTTP/1.1\r\n"
        "Host: {}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: {}\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "User-Agent: {}\r\n"
        "\r\n",
        m_path, hostHeader, m_secKey, userAgent));

    auto self = shared_from_this();
    asio::async_write(m_socket, asio::buffer(*request),
                      [self, generation, request](const asio::error_code &ec, std::size_t)
                      {
                          if (generation != self->m_generation)
                              return;
                          if (ec)
                          {
                              self->Fail("el sıkışma isteği gönderilemedi: " + SystemErrorText(ec));
                              return;
                          }

                          asio::async_read_until(self->m_socket, self->m_handshakeBuffer, "\r\n\r\n",
                                                 [self, generation](const asio::error_code &ec, std::size_t headerSize)
                                                 {
                                                     if (generation != self->m_generation)
                                                         return;
                                                     if (ec)
                                                     {
                                                         self->Fail("el sıkışma yanıtı okunamadı: " + SystemErrorText(ec));
                                                         return;
                                                     }
                                                     self->OnHandshakeResponse(generation, headerSize);
                                                 });
                      });
}

void WebSocketClient::OnHandshakeResponse(uint64_t generation, std::size_t headerSize)
{
    auto data = m_handshakeBuffer.data();
    std::string header(asio::buffers_begin(data), asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(headerSize));
    m_handshakeBuffer.consume(headerSize);

    // Başlıktan sonra gelmiş olabilecek frame verilerini sakla.
    if (m_handshakeBuffer.size() > 0)
    {
        auto rest = m_handshakeBuffer.data();
        m_rxBuffer.assign(asio::buffers_begin(rest), asio::buffers_end(rest));
        m_handshakeBuffer.consume(m_handshakeBuffer.size());
    }

    std::string statusLine = header.substr(0, header.find("\r\n"));
    if (statusLine.find(" 101") == std::string::npos)
    {
        Fail("sunucu WebSocket yükseltmesini reddetti: " + statusLine);
        return;
    }

    std::string lowerHeader = ToLower(header);
    const std::string acceptName = "\r\nsec-websocket-accept:";
    size_t pos = lowerHeader.find(acceptName);
    if (pos == std::string::npos)
    {
        Fail("Sec-WebSocket-Accept başlığı yok");
        return;
    }
    size_t valueBegin = pos + acceptName.size();
    size_t valueEnd = header.find("\r\n", valueBegin);
    std::string accept = Trim(header.substr(valueBegin, valueEnd - valueBegin));

    std::string source = m_secKey + kWebSocketGuid;
    auto digest = Sha1(source.data(), source.size());
    if (accept != Base64Encode(digest.data(), digest.size()))
    {
        Fail("Sec-WebSocket-Accept doğrulanamadı");
        return;
    }

    m_state = State::Open;
    m_lastReceive = std::chrono::steady_clock::now();
    ScheduleKeepAlive(generation);

    if (m_handlers.onOpen)
        m_handlers.onOpen();

    if (generation != m_generation || !ProcessFrames(generation))
        return;
    DoRead(generation);
}

void WebSocketClient::DoRead(uint64_t generation)
{
    m_socket.async_read_some(asio::buffer(m_readBuffer),
                             [self = shared_from_this(), generation](const asio::error_code &ec, std::size_t bytes)
                             {
                                 if (generation != self->m_generation)
                                     return;
                                 if (ec)
                                 {
                                     self->Fail(ec == asio::error::eof ? "sunucu bağlantıyı kapattı" : "okuma hatası: " + SystemErrorText(ec));
                                     return;
                                 }

                                 self->m_lastReceive = std::chrono::steady_clock::now();
                                 self->m_rxBuffer.insert(self->m_rxBuffer.end(), self->m_readBuffer.begin(), self->m_readBuffer.begin() + bytes);
                                 if (self->ProcessFrames(generation))
                                     self->DoRead(generation);
                             });
}

bool WebSocketClient::ProcessFrames(uint64_t generation)
{
    size_t offset = 0;
    while (m_rxBuffer.size() - offset >= 2)
    {
        const uint8_t *p = m_rxBuffer.data() + offset;
        size_t available = m_rxBuffer.size() - offset;

        bool fin = (p[0] & 0x80) != 0;
        uint8_t opcode = p[0] & 0x0F;
        bool masked = (p[1] & 0x80) != 0;
        uint64_t length = p[1] & 0x7F;
        size_t pos = 2;

        if (length == 126)
        {
            if (available < 4)
                break;
            length = (uint64_t(p[2]) << 8) | uint64_t(p[3]);
            pos = 4;
        }
        else if (length == 127)
        {
            if (available < 10)
                break;
            length = 0;
            for (int i = 0; i < 8; ++i)
                length = (length << 8) | p[2 + i];
            pos = 10;
        }

        uint8_t mask[4] = {};
        if (masked)
        {
            if (available < pos + 4)
                break;
            std::copy(p + pos, p + pos + 4, mask);
            pos += 4;
        }

        if (length > kMaxMessageSize)
        {
            Fail("çok büyük WebSocket mesajı");
            return false;
        }
        if (available < pos + length)
            break;

        std::vector<uint8_t> payload(p + pos, p + pos + length);
        if (masked)
        {
            for (size_t i = 0; i < payload.size(); ++i)
                payload[i] ^= mask[i % 4];
        }
        offset += pos + static_cast<size_t>(length);

        if (opcode == kOpContinuation)
        {
            m_fragment.insert(m_fragment.end(), payload.begin(), payload.end());
            if (m_fragment.size() > kMaxMessageSize)
            {
                Fail("çok büyük WebSocket mesajı");
                return false;
            }
            if (fin)
            {
                HandleFrame(m_fragmentOpcode, std::move(m_fragment));
                m_fragment.clear();
            }
        }
        else if ((opcode == kOpText || opcode == kOpBinary) && !fin)
        {
            m_fragmentOpcode = opcode;
            m_fragment = std::move(payload);
        }
        else
        {
            HandleFrame(opcode, std::move(payload));
        }

        if (generation != m_generation || m_state != State::Open)
            return false;
    }

    m_rxBuffer.erase(m_rxBuffer.begin(), m_rxBuffer.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}

void WebSocketClient::HandleFrame(uint8_t opcode, std::vector<uint8_t> &&payload)
{
    switch (opcode)
    {
    case kOpText:
    case kOpBinary:
        if (m_handlers.onMessage)
            m_handlers.onMessage(std::string(payload.begin(), payload.end()));
        break;
    case kOpPing:
        SendFrame(kOpPong, payload.data(), payload.size());
        break;
    case kOpPong:
        break;
    case kOpClose:
        Fail("sunucu bağlantıyı kapattı");
        break;
    default:
        Fail(std::format("bilinmeyen WebSocket opcode: {}", opcode));
        break;
    }
}

void WebSocketClient::SendFrame(uint8_t opcode, const void *data, size_t size)
{
    std::vector<uint8_t> frame;
    frame.reserve(size + 14);
    frame.push_back(static_cast<uint8_t>(0x80 | opcode));

    // İstemciden sunucuya giden frame'ler maskelenmek zorunda.
    if (size < 126)
    {
        frame.push_back(static_cast<uint8_t>(0x80 | size));
    }
    else if (size <= 0xFFFF)
    {
        frame.push_back(0x80 | 126);
        frame.push_back(static_cast<uint8_t>(size >> 8));
        frame.push_back(static_cast<uint8_t>(size));
    }
    else
    {
        frame.push_back(0x80 | 127);
        for (int i = 7; i >= 0; --i)
            frame.push_back(static_cast<uint8_t>(static_cast<uint64_t>(size) >> (i * 8)));
    }

    uint8_t mask[4];
    for (auto &b : mask)
        b = static_cast<uint8_t>(m_random());
    frame.insert(frame.end(), mask, mask + 4);

    auto bytes = static_cast<const uint8_t *>(data);
    size_t start = frame.size();
    frame.resize(start + size);
    for (size_t i = 0; i < size; ++i)
        frame[start + i] = bytes[i] ^ mask[i % 4];

    bool idle = m_writeQueue.empty();
    m_writeQueue.push_back(std::move(frame));
    if (idle)
        DoWrite(m_generation);
}

void WebSocketClient::DoWrite(uint64_t generation)
{
    asio::async_write(m_socket, asio::buffer(m_writeQueue.front()),
                      [self = shared_from_this(), generation](const asio::error_code &ec, std::size_t)
                      {
                          if (generation != self->m_generation)
                              return;
                          if (ec)
                          {
                              self->Fail("yazma hatası: " + SystemErrorText(ec));
                              return;
                          }

                          self->m_writeQueue.pop_front();
                          if (!self->m_writeQueue.empty())
                              self->DoWrite(generation);
                      });
}

void WebSocketClient::ScheduleKeepAlive(uint64_t generation)
{
    m_keepAliveTimer.expires_after(kPingInterval);
    m_keepAliveTimer.async_wait([self = shared_from_this(), generation](const asio::error_code &ec)
                                {
        if (ec || generation != self->m_generation || self->m_state != State::Open)
            return;

        if (std::chrono::steady_clock::now() - self->m_lastReceive > kReceiveTimeout)
        {
            self->Fail("sunucudan yanıt alınamıyor");
            return;
        }

        self->SendFrame(kOpPing, nullptr, 0);
        self->ScheduleKeepAlive(generation); });
}

void WebSocketClient::Fail(const std::string &reason)
{
    State previous = m_state.exchange(State::Closed);
    if (previous == State::Closed || previous == State::Idle)
    {
        m_state = previous;
        return;
    }

    ++m_generation;
    asio::error_code ignored;
    m_keepAliveTimer.cancel();
    m_resolver.cancel();
    m_socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    m_socket.close(ignored);
    m_socket = asio::ip::tcp::socket(m_strand);
    m_writeQueue.clear();
    m_rxBuffer.clear();
    m_fragment.clear();

    if (m_handlers.onClose)
        m_handlers.onClose(reason, previous == State::Open);

    if (!m_stopped && m_reconnectDelay.count() > 0)
    {
        m_reconnectTimer.expires_after(m_reconnectDelay);
        m_reconnectTimer.async_wait([self = shared_from_this()](const asio::error_code &ec)
                                    {
            if (ec || self->m_stopped)
                return;
            if (self->m_state == State::Closed)
                self->DoConnect(); });
    }
}
