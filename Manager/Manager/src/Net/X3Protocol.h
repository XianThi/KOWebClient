#pragma once

#include "Net/ByteBuffer.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

// X3R1 TCP protokolü (ManagerApp ThirdParty/x3client/common/Protocol.hpp'den birebir aktarıldı).
// Tüm sayılar big endian. Başlık: "X3R1" | tip (u16) | gövde uzunluğu (u16).
enum class X3PacketType : uint16_t
{
    HandshakeRequest = 1,   // sunucu -> istemci, gövde yok
    HandshakeResponse = 2,  // istemci -> sunucu: i32 version + 35 bayt GUID
    HandshakeAccepted = 3,  // sunucu -> istemci, gövde yok
    Ping = 4,               // u32 token (iki yön)
    Pong = 5,               // aynı token
    Request = 6,            // requestId u32 + context u64 + 1..16384 giriş
    Response = 7,           // requestId u32 + context u64 + sessionId u64 + inputSize u32 + responseSize u32 + input + response
    RequestError = 8,       // requestId u32 + context u64 + status u32
    RequestPending = 9,     // eski sürüm, üretilmez
    GuidRegenerate = 10,    // u32 neden: 1 = aynı GUID aktif bağlantıda, 2 = geçersiz GUID
    GuidUnique = 11,        // kabul edilen 35 bayt GUID
};

class X3Protocol
{
public:
    X3Protocol() = delete;

    static constexpr size_t GuidLength = 35;
    static constexpr size_t HeaderLength = 8;
    static constexpr size_t HandshakeLength = 4 + GuidLength;
    static constexpr size_t MaxBridgeBuffer = 16 * 1024;
    static constexpr size_t MaxPayload = 28 + 2 * MaxBridgeBuffer;

    static void Put32(uint8_t* p, uint32_t v)
    {
        p[0] = static_cast<uint8_t>(v >> 24);
        p[1] = static_cast<uint8_t>(v >> 16);
        p[2] = static_cast<uint8_t>(v >> 8);
        p[3] = static_cast<uint8_t>(v);
    }
    static uint32_t Get32(const uint8_t* p)
    {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }
    static void Put64(uint8_t* p, uint64_t v)
    {
        Put32(p, static_cast<uint32_t>(v >> 32));
        Put32(p + 4, static_cast<uint32_t>(v));
    }
    static uint64_t Get64(const uint8_t* p)
    {
        return (uint64_t(Get32(p)) << 32) | Get32(p + 4);
    }

    // 35 karakter, yalnızca harf/rakam/tire. İstemci biçimi: xxxxxxxx-xxxx-xxxx-xxxxxxxxxxxxxxxx
    static bool ValidGuid(const std::string& guid)
    {
        if (guid.size() != GuidLength)
            return false;
        for (unsigned char c : guid)
        {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'))
                return false;
        }
        return true;
    }

    static bool DecodeHeader(const std::array<uint8_t, HeaderLength>& h, X3PacketType& type, size_t& length)
    {
        if (h[0] != 'X' || h[1] != '3' || h[2] != 'R' || h[3] != '1')
            return false;
        type = static_cast<X3PacketType>((uint16_t(h[4]) << 8) | h[5]);
        length = (size_t(h[6]) << 8) | h[7];
        switch (type)
        {
        case X3PacketType::HandshakeRequest:
        case X3PacketType::HandshakeAccepted:
            return length == 0;
        // Geçersiz önerileri de sınırla ki sunucu yenisini isteyebilsin.
        case X3PacketType::HandshakeResponse:
            return length >= 4 && length <= 260;
        case X3PacketType::GuidRegenerate:
            return length == 4;
        case X3PacketType::GuidUnique:
            return length == GuidLength;
        case X3PacketType::Ping:
        case X3PacketType::Pong:
            return length == 4;
        case X3PacketType::Request:
            return length > 12 && length <= 12 + MaxBridgeBuffer;
        case X3PacketType::Response:
            return length >= 28 && length <= MaxPayload;
        case X3PacketType::RequestError:
        case X3PacketType::RequestPending:
            return length == 16;
        default:
            return false;
        }
    }

    static std::shared_ptr<const Bytes> Encode(X3PacketType type, const Bytes& body = {})
    {
        auto result = std::make_shared<Bytes>(HeaderLength + body.size());
        auto& b = *result;
        b[0] = 'X'; b[1] = '3'; b[2] = 'R'; b[3] = '1';
        const auto t = static_cast<uint16_t>(type);
        b[4] = static_cast<uint8_t>(t >> 8);
        b[5] = static_cast<uint8_t>(t);
        b[6] = static_cast<uint8_t>(body.size() >> 8);
        b[7] = static_cast<uint8_t>(body.size());
        std::copy(body.begin(), body.end(), b.begin() + HeaderLength);
        return result;
    }

    static Bytes Number(uint32_t number)
    {
        Bytes b(4);
        Put32(b.data(), number);
        return b;
    }

    static Bytes Handshake(int32_t version, const std::string& guid)
    {
        uint32_t bits;
        std::memcpy(&bits, &version, sizeof(bits));
        Bytes b = Number(bits);
        b.insert(b.end(), guid.begin(), guid.end());
        return b;
    }
};
