#pragma once

#include <cstdint>
#include <format>
#include <string>

// TCP bağlantılarının üzerinden geçeceği proxy (SOCKS5, SOCKS4/4a veya HTTP CONNECT).
// SOCKS4'te şifre yoktur; kullanıcı adı USERID alanında gönderilir.
struct ProxyConfig
{
    enum class Type : uint8_t
    {
        None,
        Socks5,
        Http,
        Socks4,
    };

    Type type = Type::None;
    std::string host;
    uint16_t port = 0;
    std::string username;
    std::string password;

    bool Enabled() const { return type != Type::None && !host.empty() && port != 0; }

    const char* TypeName() const
    {
        switch (type)
        {
        case Type::Socks5: return "socks5";
        case Type::Http:   return "http";
        case Type::Socks4: return "socks4";
        default:           return "none";
        }
    }

    // Şifre içermez; loglama ve durum bilgisi için.
    std::string ToString() const
    {
        return Enabled() ? std::format("{}://{}:{}", TypeName(), host, port) : std::string();
    }
};
