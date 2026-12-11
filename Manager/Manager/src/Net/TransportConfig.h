#pragma once

#include <cstdint>
#include <string>

enum class TransportMode : uint8_t
{
    Tcp        = 0, // Doğrudan TCP (+ SOCKS4/SOCKS5/HTTP proxy)
    WsResumeV1 = 1, // ws:// veya wss:// + KoResumeLink v1 (?v=1, MSG_WELCOME/DATA/ACK/BYE)
    WsRaw      = 2, // ws:// veya wss:// ham ikili WebSocket çerçeveleri
};

inline const char* ToString(TransportMode mode)
{
    switch (mode)
    {
    case TransportMode::Tcp:        return "tcp";
    case TransportMode::WsResumeV1: return "ws_resume_v1";
    case TransportMode::WsRaw:      return "ws_raw";
    }
    return "tcp";
}

struct TransportConfig
{
    TransportMode mode = TransportMode::Tcp;
    std::string wsBaseUrl; // Örn: "wss://play.mykoretro.com/tcp"
    std::string wsOrigin;  // Opsiyonel (boşsa wsBaseUrl kökeninden otomatik üretilir)
    bool spoofForwardedFor = false;
    std::string spoofRealIp;          // boşsa otomatik üretilir
    bool IsWebSocket() const { return mode != TransportMode::Tcp; }
};
