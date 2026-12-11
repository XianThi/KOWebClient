#pragma once

#include "Net/ByteBuffer.h"
#include "Net/TransportConfig.h"

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

enum class ProtocolId : uint8_t
{
    UskoModern = 0, // Güncel USKO / 2xxx (F2/2B AES-CBC, PW-TOKEN, 4 slot)
    Ko1298     = 1, // 1298 / 1299 klasik PVP (şifresiz lobi F5/F3, düz şifre, 2B JvCryption, 3 slot)
};

enum class LobbyCryptoMode : uint8_t
{
    None  = 0,
    AesF2 = 1,
};

enum class GameCryptoMode : uint8_t
{
    None       = 0,
    Aes2B      = 1,
    JvCryption = 2,
};

enum class PasswordMode : uint8_t
{
    PwToken = 0,
    Plain   = 1,
};

const char* ToString(ProtocolId id);
const char* ToString(LobbyCryptoMode mode);
const char* ToString(GameCryptoMode mode);
const char* ToString(PasswordMode mode);

// Sunucu bazlı protokol / kripto / opsiyonel modül profili.
struct ProtocolConfig
{
    ProtocolId protocol = ProtocolId::UskoModern;
    uint16_t clientVersion = 0;       // 0: sürüm kontrolü yapılmaz
    bool gameHostFixed = false;       // true: F5 IP'si yerine gameHost kullanılır
    std::string gameHost;
    TransportConfig transport;        // TCP | WSS KoResumeLink v1 | WSS Raw

    LobbyCryptoMode lobbyCrypto = LobbyCryptoMode::AesF2;
    GameCryptoMode gameCrypto = GameCryptoMode::Aes2B;
    Bytes privateKey;                 // JvCryption 8 bayt private key
    Bytes publicKey;                  // Opsiyonel sabit 8 bayt public key (boşsa 2B'den alınır)
    uint8_t compressHeader = 12;      // 0x42 LZF başlık boyutu: 8 (1298) veya 12 (modern)

    PasswordMode passwordMode = PasswordMode::PwToken;
    bool autoKickOnline = false;      // 1298 AUTH_IN_GAME (5) -> WIZ_KICKOUT (0x51)

    // Opsiyonel modüller
    bool x3Enabled = true;
    bool captchaEnabled = true;
    bool otpEnabled = true;

    bool IsKo1298() const { return protocol == ProtocolId::Ko1298; }

    static ProtocolConfig UskoModern();
    static ProtocolConfig Ko1298();

    // Web'den gelen player.start / server.probe argümanlarından profili kurar.
    // Hatalı hex anahtar veya bilinmeyen modda std::runtime_error fırlatır.
    static ProtocolConfig FromArgs(const nlohmann::json& args);
    nlohmann::json ToJson() const;
};

// 16 hex karakteri 8 bayta çevirir (boşluk / ':' / '-' temizlenir).
Bytes ParseHexKey8(const std::string& hex, const char* label);
std::string BytesToHex(const Bytes& bytes);
