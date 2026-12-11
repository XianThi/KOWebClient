#include "Net/WsBridgeTransport.h"
#include "Core/Logger.h"
#include "Core/SystemErrorText.h"

#include <cstring>
#include <format>
#include <thread>

#include <windows.h>
#include <winhttp.h>
#include <random>

#pragma comment(lib, "winhttp.lib")

namespace
{
    // KoResumeLink v1 sabitleri (KnightOnline-Godot/net/resume_link.gd)
    constexpr uint8_t kResumeVersion = 1;
    constexpr uint8_t kMsgData = 3;
    constexpr uint8_t kMsgAck = 4;
    constexpr uint8_t kMsgBye = 5;
    constexpr uint8_t kMsgWelcome = 129;                         // 0x81
    constexpr uint8_t kMsgDownData = 131;                        // 0x83
    constexpr uint8_t kMsgDownAck = 132;                         // 0x84
    constexpr size_t kWelcomeSize = 1 + 1 + 16 + 16 + 8 + 2 + 2; // 46 bayt
    constexpr int64_t kAckBytesThresh = 32 * 1024;

    std::wstring Widen(const std::string &text)
    {
        if (text.empty())
            return {};
        int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
        std::wstring wide(static_cast<size_t>(count), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
        return wide;
    }

    std::string LastWinHttpError(const char *op)
    {
        const DWORD code = GetLastError();
        return std::string(op) + " başarısız (hata " + std::to_string(code) + ": " + SystemErrorText(code, "winhttp.dll") + ")";
    }

    int64_t ReadI64LE(const uint8_t *p)
    {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v |= static_cast<uint64_t>(p[i]) << (8 * i);
        return static_cast<int64_t>(v);
    }

    uint16_t ReadU16LE(const uint8_t *p)
    {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }

    void WriteI64LE(uint8_t *p, int64_t val)
    {
        uint64_t v = static_cast<uint64_t>(val);
        for (int i = 0; i < 8; ++i)
            p[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFF);
    }
    bool IsReservedRange(uint32_t ip)
    {
        // ip, network byte order DEĞİL — host byte order'da uint32_t (örn. 0x01020304 = 1.2.3.4)
        // Aşağıdaki kontroller CIDR bloklarını maskeler.

        // 0.0.0.0/8      "Bu ağ"
        if ((ip & 0xFF000000u) == 0x00000000u)
            return true;

        // 10.0.0.0/8     Özel
        if ((ip & 0xFF000000u) == 0x0A000000u)
            return true;

        // 100.64.0.0/10  CGNAT (RFC 6598)
        if ((ip & 0xFFC00000u) == 0x64400000u)
            return true;

        // 127.0.0.0/8    Loopback
        if ((ip & 0xFF000000u) == 0x7F000000u)
            return true;

        // 169.254.0.0/16 Link-local
        if ((ip & 0xFFFF0000u) == 0xA9FE0000u)
            return true;

        // 172.16.0.0/12  Özel
        if ((ip & 0xFFF00000u) == 0xAC100000u)
            return true;

        // 192.0.0.0/24   IETF protokol atamaları
        if ((ip & 0xFFFFFF00u) == 0xC0000000u)
            return true;

        // 192.0.2.0/24   TEST-NET-1 (RFC 5737) — belge/test
        if ((ip & 0xFFFFFF00u) == 0xC0000200u)
            return true;

        // 192.168.0.0/16 Özel
        if ((ip & 0xFFFF0000u) == 0xC0A80000u)
            return true;

        // 198.18.0.0/15  Benchmark (RFC 2544)
        if ((ip & 0xFFFE0000u) == 0xC6120000u)
            return true;

        // 198.51.100.0/24 TEST-NET-2 (RFC 5737)
        if ((ip & 0xFFFFFF00u) == 0xC6336400u)
            return true;

        // 203.0.113.0/24 TEST-NET-3 (RFC 5737)
        if ((ip & 0xFFFFFF00u) == 0xCB007100u)
            return true;

        // 224.0.0.0/4    Multicast
        if ((ip & 0xF0000000u) == 0xE0000000u)
            return true;

        // 240.0.0.0/4    Ayrılmış (255.255.255.255 dahil)
        if ((ip & 0xF0000000u) == 0xF0000000u)
            return true;

        return false;
    }
    std::string GenerateRandomPublicIp()
    {
        static thread_local std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<int> oct(1, 254);

        for (int attempt = 0; attempt < 32; ++attempt)
        {
            const int a = oct(rng);
            const int b = oct(rng);
            const int c = oct(rng);
            const int d = oct(rng);

            const uint32_t packed = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d);

            if (!IsReservedRange(packed))
                return std::format("{}.{}.{}.{}", a, b, c, d);
        }

        // Teorik olarak buraya düşmez; güvenlik ağı
        return "1.1.1.1";
    }
    std::string GenerateRandomHwid()
    {
        static thread_local std::mt19937_64 rng{std::random_device{}()};
        std::uniform_int_distribution<int> byteDist(0, 255);

        std::array<uint8_t, 16> b{};
        for (auto &x : b)
            x = static_cast<uint8_t>(byteDist(rng));

        // UUIDv4 versiyon/variant bitleri
        b[6] = (b[6] & 0x0F) | 0x40;
        b[8] = (b[8] & 0x3F) | 0x80;

        return std::format(
            "{:02x}{:02x}{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
            b[0], b[1], b[2], b[3],
            b[4], b[5],
            b[6], b[7],
            b[8], b[9],
            b[10], b[11], b[12], b[13], b[14], b[15]);
    }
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
            Browser::Chrome,Browser::Edge, Browser::Firefox, Browser::Safari};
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
} // namespace

WsBridgeTransport::WsBridgeTransport(Strand strand, TransportConfig config)
    : m_strand(std::move(strand)), m_config(std::move(config)), m_ackTimer(m_strand)
{
}

WsBridgeTransport::~WsBridgeTransport()
{
    CloseHandles();
}

void WsBridgeTransport::Connect(const std::string &targetHost, uint16_t targetPort,
                                std::chrono::milliseconds timeout, const ProxyConfig &proxy)
{
    auto self = shared_from_this();
    std::thread([self, targetHost, targetPort, timeout, proxy]()
                { self->RunWorker(targetHost, targetPort, timeout, proxy); })
        .detach();
}

void WsBridgeTransport::Close()
{
    if (m_closed.exchange(true))
        return;

    asio::post(m_strand, [self = shared_from_this()]()
               { self->m_ackTimer.cancel(); });

    // KoResumeLink v1 ise temiz kapanış için MSG_BYE gönder
    if (m_config.mode == TransportMode::WsResumeV1 && m_connected.load())
    {
        std::lock_guard lock(m_sendMutex);
        const uint8_t bye = kMsgBye;
        SendBinaryFrameLocked(&bye, 1);
    }

    HINTERNET ws = nullptr;
    {
        std::lock_guard lock(m_handleMutex);
        ws = static_cast<HINTERNET>(m_ws);
    }
    if (ws)
        WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);

    CloseHandles();
}

void WsBridgeTransport::CloseHandles()
{
    HINTERNET ws = nullptr, req = nullptr, conn = nullptr, sess = nullptr;
    {
        std::lock_guard lock(m_handleMutex);
        ws = static_cast<HINTERNET>(m_ws);
        m_ws = nullptr;
        req = static_cast<HINTERNET>(m_request);
        m_request = nullptr;
        conn = static_cast<HINTERNET>(m_connection);
        m_connection = nullptr;
        sess = static_cast<HINTERNET>(m_session);
        m_session = nullptr;
    }
    if (ws)
        WinHttpCloseHandle(ws);
    if (req)
        WinHttpCloseHandle(req);
    if (conn)
        WinHttpCloseHandle(conn);
    if (sess)
        WinHttpCloseHandle(sess);
}

bool WsBridgeTransport::SendBinaryFrameLocked(const uint8_t *data, size_t size)
{
    if (m_closed.load())
        return false;
    HINTERNET ws = nullptr;
    {
        std::lock_guard lock(m_handleMutex);
        ws = static_cast<HINTERNET>(m_ws);
    }
    if (!ws)
        return false;
    const DWORD err = WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                           const_cast<uint8_t *>(data), static_cast<DWORD>(size));
    return err == ERROR_SUCCESS;
}

bool WsBridgeTransport::Send(const std::vector<uint8_t> &bytes)
{
    if (!m_connected.load() || m_closed.load() || bytes.empty())
        return false;

    std::lock_guard lock(m_sendMutex);
    if (m_config.mode == TransportMode::WsResumeV1)
    {
        std::vector<uint8_t> frame(1 + 8 + bytes.size());
        frame[0] = kMsgData;
        WriteI64LE(frame.data() + 1, m_upTotal);
        std::memcpy(frame.data() + 9, bytes.data(), bytes.size());
        if (!SendBinaryFrameLocked(frame.data(), frame.size()))
            return false;
        m_upTotal += static_cast<int64_t>(bytes.size());
        return true;
    }
    return SendBinaryFrameLocked(bytes.data(), bytes.size());
}

void WsBridgeTransport::SendAckIfDue(bool force)
{
    if (m_config.mode != TransportMode::WsResumeV1 || !m_connected.load() || m_closed.load())
        return;

    std::lock_guard lock(m_sendMutex);
    if (!m_ackDue && !force)
        return;
    if (!force && m_downReceived == m_downAcked && !m_ackDue)
        return;

    uint8_t msg[9]{};
    msg[0] = kMsgAck;
    WriteI64LE(msg + 1, m_downReceived);
    if (SendBinaryFrameLocked(msg, sizeof(msg)))
    {
        m_downAcked = m_downReceived;
        m_ackDue = false;
    }
}

void WsBridgeTransport::ScheduleAckTimer()
{
    if (m_config.mode != TransportMode::WsResumeV1 || m_closed.load())
        return;
    auto self = shared_from_this();
    m_ackTimer.expires_after(std::chrono::seconds(1));
    m_ackTimer.async_wait([self](const asio::error_code &ec)
                          {
        if (ec || self->m_closed.load())
            return;
        self->SendAckIfDue(false);
        self->ScheduleAckTimer(); });
}

void WsBridgeTransport::NotifyFailed(const std::string &reason)
{
    if (m_notifiedEnd.exchange(true))
        return;
    auto self = shared_from_this();
    asio::post(m_strand, [self, reason]()
               {
        self->m_ackTimer.cancel();
        if (self->m_handlers.onConnectFailed)
            self->m_handlers.onConnectFailed(reason); });
}

void WsBridgeTransport::NotifyDisconnected(const std::string &reason)
{
    if (m_notifiedEnd.exchange(true))
        return;
    auto self = shared_from_this();
    asio::post(m_strand, [self, reason]()
               {
        self->m_ackTimer.cancel();
        if (self->m_handlers.onDisconnected)
            self->m_handlers.onDisconnected(reason); });
}

bool WsBridgeTransport::HandleBinaryMessage(const std::vector<uint8_t> &msg, std::string &error)
{
    if (m_config.mode == TransportMode::WsRaw)
    {
        if (!msg.empty())
        {
            auto self = shared_from_this();
            auto copy = msg;
            asio::post(m_strand, [self, data = std::move(copy)]() mutable
                       {
                if (!self->m_closed.load() && self->m_handlers.onData)
                    self->m_handlers.onData(std::move(data)); });
        }
        return true;
    }

    // ---- KoResumeLink v1 ----
    if (msg.empty())
    {
        error = "WSS köprü protokol hatası: boş ileti";
        return false;
    }

    const uint8_t kind = msg[0];
    if (!m_welcomed)
    {
        if (kind != kMsgWelcome || msg.size() != kWelcomeSize || msg[1] != kResumeVersion)
        {
            error = std::format("WSS köprü protokol hatası: WELCOME bekleniyordu (kod {}, {} bayt)", int(kind), msg.size());
            return false;
        }
        {
            std::lock_guard lock(m_sendMutex);
            m_graceSec = ReadU16LE(msg.data() + 42);
            m_heartbeatSec = ReadU16LE(msg.data() + 44);
            m_welcomed = true;
        }
        m_connected = true;
        auto self = shared_from_this();
        asio::post(m_strand, [self]()
                   {
            if (self->m_closed.load())
                return;
            self->ScheduleAckTimer();
            if (self->m_handlers.onConnected)
                self->m_handlers.onConnected(); });
        return true;
    }

    if (kind == kMsgDownData)
    {
        if (msg.size() < 9)
        {
            error = "WSS köprü protokol hatası: kısa DOWN_DATA";
            return false;
        }
        const int64_t offset = ReadI64LE(msg.data() + 1);
        const size_t payloadLen = msg.size() - 9;
        std::vector<uint8_t> freshBytes;
        bool immediateAck = false;
        {
            std::lock_guard lock(m_sendMutex);
            if (offset > m_downReceived)
            {
                error = "WSS köprü protokol hatası: aşağı veri boşluğu";
                return false;
            }
            const int64_t fresh = offset + static_cast<int64_t>(payloadLen) - m_downReceived;
            if (fresh > 0)
            {
                const size_t skip = payloadLen - static_cast<size_t>(fresh);
                freshBytes.assign(msg.begin() + 9 + static_cast<std::ptrdiff_t>(skip), msg.end());
                m_downReceived += fresh;
                m_ackDue = true;
                if (m_downReceived - m_downAcked >= kAckBytesThresh)
                    immediateAck = true;
            }
        }
        if (immediateAck)
            SendAckIfDue(true);
        if (!freshBytes.empty())
        {
            auto self = shared_from_this();
            asio::post(m_strand, [self, data = std::move(freshBytes)]() mutable
                       {
                if (!self->m_closed.load() && self->m_handlers.onData)
                    self->m_handlers.onData(std::move(data)); });
        }
        return true;
    }

    if (kind == kMsgDownAck)
    {
        if (msg.size() != 9)
        {
            error = "WSS köprü protokol hatası: geçersiz DOWN_ACK";
            return false;
        }
        {
            std::lock_guard lock(m_sendMutex);
            m_ackDue = true;
        }
        SendAckIfDue(true);
        return true;
    }

    error = std::format("WSS köprü protokol hatası: bilinmeyen ileti türü {}", int(kind));
    return false;
}

void WsBridgeTransport::RunWorker(std::string targetHost, uint16_t targetPort,
                                  std::chrono::milliseconds timeout, ProxyConfig proxy)
{
    // 1) URL kurulumu: <wsBaseUrl>/<targetHost>/<targetPort>[?v=1]
    std::string base = m_config.wsBaseUrl;
    while (!base.empty() && base.back() == '/')
        base.pop_back();

    bool secure = false;
    std::string httpUrl;
    if (base.rfind("wss://", 0) == 0)
    {
        secure = true;
        httpUrl = "https://" + base.substr(6);
    }
    else if (base.rfind("ws://", 0) == 0)
    {
        secure = false;
        httpUrl = "http://" + base.substr(5);
    }
    else
    {
        NotifyFailed("Geçersiz WebSocket adresi (ws:// veya wss:// olmalı): " + base);
        return;
    }

    httpUrl += "/" + targetHost + "/" + std::to_string(targetPort);
    if (m_config.mode == TransportMode::WsResumeV1)
        httpUrl += (httpUrl.find('?') == std::string::npos ? "?v=1" : "&v=1");

    const std::wstring wUrl = Widen(httpUrl);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &parts))
    {
        NotifyFailed("WebSocket URL ayrıştırılamadı: " + httpUrl);
        return;
    }

    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty())
        path = L"/";

    // 2) WinHTTP oturumu (HTTP proxy varsa uygulanır)
    DWORD accessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
    std::wstring proxyStr;
    if (proxy.type == ProxyConfig::Type::Http && !proxy.host.empty() && proxy.port != 0)
    {
        accessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        proxyStr = Widen(proxy.host + ":" + std::to_string(proxy.port));
    }
    std::string userAgent = GenerateRandomUserAgent();
    HINTERNET session = WinHttpOpen(
        Widen(userAgent).c_str(),
        accessType,
        proxyStr.empty() ? WINHTTP_NO_PROXY_NAME : proxyStr.c_str(),
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session)
    {
        NotifyFailed(LastWinHttpError("WinHttpOpen"));
        return;
    }
    {
        std::lock_guard lock(m_handleMutex);
        m_session = session;
    }

    const int connectMs = static_cast<int>(timeout.count());
    // Alım zaman aşımı 0 (sonsuz): WebSocket bağlantısı uzun süre açık kalabilir
    WinHttpSetTimeouts(session, connectMs, connectMs, connectMs, 0);

    HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connection)
    {
        NotifyFailed(LastWinHttpError("WinHttpConnect"));
        CloseHandles();
        return;
    }
    {
        std::lock_guard lock(m_handleMutex);
        m_connection = connection;
    }

    const DWORD flags = secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request)
    {
        NotifyFailed(LastWinHttpError("WinHttpOpenRequest"));
        CloseHandles();
        return;
    }
    {
        std::lock_guard lock(m_handleMutex);
        m_request = request;
    }

    if (proxy.type == ProxyConfig::Type::Http && !proxy.username.empty())
    {
        const std::wstring u = Widen(proxy.username);
        const std::wstring p = Widen(proxy.password);
        WinHttpSetOption(request, WINHTTP_OPTION_PROXY_USERNAME, const_cast<wchar_t *>(u.c_str()), static_cast<DWORD>(u.size()));
        WinHttpSetOption(request, WINHTTP_OPTION_PROXY_PASSWORD, const_cast<wchar_t *>(p.c_str()), static_cast<DWORD>(p.size()));
    }

    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
    {
        NotifyFailed(LastWinHttpError("WinHttpSetOption(UPGRADE_TO_WEB_SOCKET)"));
        CloseHandles();
        return;
    }

    // Origin ve standart başlıklar
    std::wstring origin = Widen(m_config.wsOrigin);
    if (origin.empty())
    {
        origin = (secure ? L"https://" : L"http://") + host;
        if ((secure && parts.nPort != 443) || (!secure && parts.nPort != 80))
            origin += L":" + std::to_wstring(parts.nPort);
    }
    std::wstring headers =
        L"Origin: " + origin + L"\r\n"
                               L"Accept-Language: tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7\r\n"
                               L"Cache-Control: no-cache\r\n"
                               L"Pragma: no-cache\r\n";
    headers += L"User-Agent: " + Widen(userAgent) + L"\r\n";
    if (m_config.spoofForwardedFor)
    {
        const std::string fakeIp = m_config.spoofRealIp.empty()
                                       ? GenerateRandomPublicIp()
                                       : m_config.spoofRealIp;

        // Her bağlantı denemesinde farklı IP üretiliyor (Connect her çağrıldığında
        // yeni WsBridgeTransport örneği oluşuyor → RunWorker yeniden çalışıyor)

        headers += L"X-Forwarded-For: " + Widen(fakeIp) + L"\r\n";
        headers += L"X-Real-IP: " + Widen(fakeIp) + L"\r\n";
        headers += L"X-Client-IP: " + Widen(fakeIp) + L"\r\n"; // bazı sunucular bunu kullanır
        // headers += L"CF-Connecting-IP: " + Widen(fakeIp) + L"\r\n";     // Cloudflare tarzı
        headers += L"True-Client-IP: " + Widen(fakeIp) + L"\r\n"; // Akamai tarzı
        headers += L"Forwarded: for=" + Widen(fakeIp) + L"\r\n";  // RFC 7239 standardı
    }
    if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr))
    {
        NotifyFailed(LastWinHttpError("WebSocket el sıkışması"));
        CloseHandles();
        return;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 101)
    {
        NotifyFailed(std::format("WebSocket yükseltme reddedildi (HTTP {})", statusCode));
        CloseHandles();
        return;
    }

    HINTERNET ws = WinHttpWebSocketCompleteUpgrade(request, 0);
    if (!ws)
    {
        NotifyFailed(LastWinHttpError("WinHttpWebSocketCompleteUpgrade"));
        CloseHandles();
        return;
    }
    {
        std::lock_guard lock(m_handleMutex);
        m_ws = ws;
        WinHttpCloseHandle(request);
        m_request = nullptr;
    }

    if (m_closed.load())
    {
        CloseHandles();
        return;
    }

    // WsRaw kipinde yükseltme tamamlanınca hemen bağlı sayılır; WsResumeV1 kipinde MSG_WELCOME beklenir.
    if (m_config.mode == TransportMode::WsRaw)
    {
        m_connected = true;
        auto self = shared_from_this();
        asio::post(m_strand, [self]()
                   {
            if (!self->m_closed.load() && self->m_handlers.onConnected)
                self->m_handlers.onConnected(); });
    }

    // 3) İkili WebSocket alım döngüsü
    std::vector<uint8_t> chunk(16 * 1024);
    std::vector<uint8_t> message;
    std::string closeReason = "WebSocket bağlantısı kapandı";

    while (!m_closed.load())
    {
        DWORD bytesRead = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE bufType = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
        const DWORD err = WinHttpWebSocketReceive(ws, chunk.data(), static_cast<DWORD>(chunk.size()), &bytesRead, &bufType);
        if (err != ERROR_SUCCESS)
        {
            if (!m_closed.load())
                closeReason = "WebSocket okuma hatası (" + std::to_string(err) + ": " + SystemErrorText(err, "winhttp.dll") + ")";
            break;
        }

        if (bufType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
        {
            USHORT code = 0;
            char reasonBuf[128]{};
            DWORD reasonLen = 0;
            if (WinHttpWebSocketQueryCloseStatus(ws, &code, reasonBuf, sizeof(reasonBuf) - 1, &reasonLen) == ERROR_SUCCESS)
                closeReason = std::format("WebSocket kapandı (kod {})", code);
            break;
        }

        if (bufType == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE || bufType == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
        {
            if (bytesRead > 0)
            {
                if (message.size() + bytesRead > 4 * 1024 * 1024)
                {
                    closeReason = "WebSocket iletisi çok büyük";
                    break;
                }
                message.insert(message.end(), chunk.begin(), chunk.begin() + bytesRead);
            }
            if (bufType == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
            {
                std::string protoErr;
                if (!HandleBinaryMessage(message, protoErr))
                {
                    closeReason = protoErr;
                    break;
                }
                message.clear();
            }
        }
    }

    const bool wasConnected = m_connected.exchange(false);
    CloseHandles();
    if (!m_closed.load())
    {
        if (wasConnected)
            NotifyDisconnected(closeReason);
        else
            NotifyFailed(closeReason);
    }
}
