#include "Game/ProtocolProfile.h"
#include "Net/Cryption.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <stdexcept>

const char *ToString(ProtocolId id)
{
    switch (id)
    {
    case ProtocolId::UskoModern:
        return "usko_modern";
    case ProtocolId::Ko1298:
        return "ko_1298";
    }
    return "usko_modern";
}

const char *ToString(LobbyCryptoMode mode)
{
    switch (mode)
    {
    case LobbyCryptoMode::None:
        return "none";
    case LobbyCryptoMode::AesF2:
        return "aes_f2";
    }
    return "aes_f2";
}

const char *ToString(GameCryptoMode mode)
{
    switch (mode)
    {
    case GameCryptoMode::None:
        return "none";
    case GameCryptoMode::Aes2B:
        return "aes_2b";
    case GameCryptoMode::JvCryption:
        return "jvcryption";
    }
    return "aes_2b";
}

const char *ToString(PasswordMode mode)
{
    switch (mode)
    {
    case PasswordMode::PwToken:
        return "pw_token";
    case PasswordMode::Plain:
        return "plain";
    }
    return "pw_token";
}

static int HexNibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

Bytes ParseHexKey8(const std::string &hex, const char *label)
{
    std::string cleaned;
    cleaned.reserve(hex.size());
    for (char c : hex)
    {
        if (c == ' ' || c == '\t' || c == ':' || c == '-')
            continue;
        cleaned.push_back(c);
    }
    if (cleaned.empty())
        return {};
    if (cleaned.size() != 16)
        throw std::runtime_error(std::format("{} tam 16 hex karakter (8 bayt) olmalı", label));

    Bytes out(8);
    for (size_t i = 0; i < 8; ++i)
    {
        int hi = HexNibble(cleaned[i * 2]);
        int lo = HexNibble(cleaned[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            throw std::runtime_error(std::format("{} geçersiz hex karakter içeriyor", label));
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return out;
}

std::string BytesToHex(const Bytes &bytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes)
    {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

ProtocolConfig ProtocolConfig::UskoModern()
{
    ProtocolConfig cfg;
    cfg.protocol = ProtocolId::UskoModern;
    cfg.clientVersion = 0;
    cfg.gameHostFixed = false;
    cfg.lobbyCrypto = LobbyCryptoMode::AesF2;
    cfg.gameCrypto = GameCryptoMode::Aes2B;
    cfg.privateKey = Cryption::LegacyPrivateKey();
    cfg.compressHeader = 12;
    cfg.passwordMode = PasswordMode::PwToken;
    cfg.autoKickOnline = false;
    cfg.x3Enabled = true;
    cfg.captchaEnabled = true;
    cfg.otpEnabled = true;
    return cfg;
}

ProtocolConfig ProtocolConfig::Ko1298()
{
    ProtocolConfig cfg;
    cfg.protocol = ProtocolId::Ko1298;
    cfg.clientVersion = 1298;
    cfg.gameHostFixed = false;
    cfg.lobbyCrypto = LobbyCryptoMode::None;
    cfg.gameCrypto = GameCryptoMode::JvCryption;
    // Klasik 1298/1299 JvCryption private key: 0x1234567890123456 (little-endian)
    cfg.privateKey = Bytes{0x56, 0x34, 0x12, 0x90, 0x78, 0x56, 0x34, 0x12};
    cfg.compressHeader = 8;
    cfg.passwordMode = PasswordMode::Plain;
    cfg.autoKickOnline = true;
    cfg.x3Enabled = false;
    cfg.captchaEnabled = false;
    cfg.otpEnabled = false;
    return cfg;
}

ProtocolConfig ProtocolConfig::FromArgs(const nlohmann::json &args)
{
    ProtocolConfig cfg = UskoModern();
    if (args.contains("protocol") && args["protocol"].is_string())
    {
        const std::string proto = args["protocol"].get<std::string>();
        if (proto == "ko_1298")
            cfg = Ko1298();
        else if (proto == "usko_modern" || proto.empty())
            cfg = UskoModern();
        else
            throw std::runtime_error("Desteklenmeyen protokol profili: " + proto);
    }

    if (args.contains("clientVersion") && args["clientVersion"].is_number_integer())
    {
        const int64_t v = args["clientVersion"].get<int64_t>();
        if (v >= 0 && v <= 65535)
            cfg.clientVersion = static_cast<uint16_t>(v);
    }

    if (args.contains("gameHostMode") && args["gameHostMode"].is_string())
        cfg.gameHostFixed = args["gameHostMode"].get<std::string>() == "fixed";
    if (args.contains("gameHost") && args["gameHost"].is_string())
        cfg.gameHost = args["gameHost"].get<std::string>();

    if (args.contains("transport") && args["transport"].is_object())
    {
        const auto &t = args["transport"];
        if (t.contains("mode") && t["mode"].is_string())
        {
            const auto v = t["mode"].get<std::string>();
            if (v == "tcp")
                cfg.transport.mode = TransportMode::Tcp;
            else if (v == "ws_resume_v1")
                cfg.transport.mode = TransportMode::WsResumeV1;
            else if (v == "ws_raw")
                cfg.transport.mode = TransportMode::WsRaw;
            else
                throw std::runtime_error("Geçersiz taşıma kipi: " + v);
        }
        if (t.contains("wsBaseUrl") && t["wsBaseUrl"].is_string())
            cfg.transport.wsBaseUrl = t["wsBaseUrl"].get<std::string>();
        if (t.contains("wsOrigin") && t["wsOrigin"].is_string())
            cfg.transport.wsOrigin = t["wsOrigin"].get<std::string>();
        if (t.contains("spoofForwardedFor"))
        {
            if (t["spoofForwardedFor"].is_boolean())
                cfg.transport.spoofForwardedFor = t["spoofForwardedFor"].get<bool>();
        }
        if (t.contains("spoofRealIp"))
        {
            if (t["spoofRealIp"].is_string())
                cfg.transport.spoofRealIp = t["spoofRealIp"].get<std::string>();
        }
        if (cfg.transport.IsWebSocket() && cfg.transport.wsBaseUrl.empty())
            throw std::runtime_error("WebSocket taşıma için wsBaseUrl gerekli");
    }

    if (args.contains("crypto") && args["crypto"].is_object())
    {
        const auto &c = args["crypto"];
        if (c.contains("lobby") && c["lobby"].is_string())
        {
            const auto v = c["lobby"].get<std::string>();
            if (v == "none")
                cfg.lobbyCrypto = LobbyCryptoMode::None;
            else if (v == "aes_f2")
                cfg.lobbyCrypto = LobbyCryptoMode::AesF2;
            else
                throw std::runtime_error("Geçersiz lobi kriptosu: " + v);
        }
        if (c.contains("game") && c["game"].is_string())
        {
            const auto v = c["game"].get<std::string>();
            if (v == "none")
                cfg.gameCrypto = GameCryptoMode::None;
            else if (v == "aes_2b")
                cfg.gameCrypto = GameCryptoMode::Aes2B;
            else if (v == "jvcryption")
                cfg.gameCrypto = GameCryptoMode::JvCryption;
            else
                throw std::runtime_error("Geçersiz oyun kriptosu: " + v);
        }
        if (c.contains("privateKeyHex") && c["privateKeyHex"].is_string())
        {
            Bytes parsed = ParseHexKey8(c["privateKeyHex"].get<std::string>(), "JvCryption Private Key");
            if (!parsed.empty())
                cfg.privateKey = std::move(parsed);
        }
        if (c.contains("publicKeyHex") && c["publicKeyHex"].is_string())
        {
            cfg.publicKey = ParseHexKey8(c["publicKeyHex"].get<std::string>(), "JvCryption Public Key");
        }
        if (c.contains("compressHeader") && c["compressHeader"].is_number_integer())
        {
            const int ch = c["compressHeader"].get<int>();
            if (ch == 8 || ch == 12)
                cfg.compressHeader = static_cast<uint8_t>(ch);
            else
                throw std::runtime_error("compressHeader 8 veya 12 olmalı");
        }
    }

    if (args.contains("auth") && args["auth"].is_object())
    {
        const auto &a = args["auth"];
        if (a.contains("passwordMode") && a["passwordMode"].is_string())
        {
            const auto v = a["passwordMode"].get<std::string>();
            if (v == "plain")
                cfg.passwordMode = PasswordMode::Plain;
            else if (v == "pw_token")
                cfg.passwordMode = PasswordMode::PwToken;
            else
                throw std::runtime_error("Geçersiz şifre biçimi: " + v);
        }
        if (a.contains("autoKickOnline") && a["autoKickOnline"].is_boolean())
            cfg.autoKickOnline = a["autoKickOnline"].get<bool>();
    }

    if (args.contains("x3Enabled") && args["x3Enabled"].is_boolean())
        cfg.x3Enabled = args["x3Enabled"].get<bool>();
    if (args.contains("captchaEnabled") && args["captchaEnabled"].is_boolean())
        cfg.captchaEnabled = args["captchaEnabled"].get<bool>();
    if (args.contains("otpEnabled") && args["otpEnabled"].is_boolean())
        cfg.otpEnabled = args["otpEnabled"].get<bool>();

    if (cfg.gameCrypto == GameCryptoMode::JvCryption && cfg.privateKey.size() != 8)
        throw std::runtime_error("JvCryption için 8 baytlık privateKey gerekli");

    return cfg;
}

nlohmann::json ProtocolConfig::ToJson() const
{
    return {
        {"protocol", ToString(protocol)},
        {"clientVersion", clientVersion},
        {"gameHostMode", gameHostFixed ? "fixed" : "from_lobby"},
        {"gameHost", gameHost},
        {"transport", {
                          {"mode", ToString(transport.mode)},
                          {"wsBaseUrl", transport.wsBaseUrl},
                          {"wsOrigin", transport.wsOrigin},
                      }},
        {"crypto", {
                       {"lobby", ToString(lobbyCrypto)},
                       {"game", ToString(gameCrypto)},
                       {"privateKeyHex", BytesToHex(privateKey)},
                       {"publicKeyHex", BytesToHex(publicKey)},
                       {"compressHeader", compressHeader},
                   }},
        {"auth", {
                     {"passwordMode", ToString(passwordMode)},
                     {"autoKickOnline", autoKickOnline},
                 }},
        {"x3Enabled", x3Enabled},
        {"captchaEnabled", captchaEnabled},
        {"otpEnabled", otpEnabled},
    };
}
