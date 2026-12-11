#include "Net/GamePacketCodec.h"

#include <cstring>

GamePacketCodec::GamePacketCodec(CodecOptions options)
{
    Configure(std::move(options));
}

void GamePacketCodec::Configure(CodecOptions options)
{
    if (options.legacyPrivateKey.size() != 8)
        options.legacyPrivateKey = Cryption::LegacyPrivateKey();
    if (options.compressHeaderSize != 8 && options.compressHeaderSize != 12)
        options.compressHeaderSize = 12;
    m_options = std::move(options);
    Reset();
    if (m_options.handshakeMode == CodecHandshakeMode::JvCryption && m_options.staticPublicKey.size() == 8)
        SetLegacy(true, m_options.staticPublicKey, m_options.legacyPrivateKey);
}

void GamePacketCodec::Encode(const Packet& packet, std::vector<uint8>& out)
{
    Bytes frame = Frame(EncodeBody(packet));
    out.insert(out.end(), frame.begin(), frame.end());
}

void GamePacketCodec::UnpackPacket(Packet packet, std::vector<Packet>& out, size_t depth)
{
    if (depth >= 8)
        throw ProtocolError("iç içe paket açma sınırı aşıldı");

    if (packet.GetOpcode() == WIZ_COMPRESS_PACKET)
    {
        Bytes inner = Cryption::UnwrapCompressed(Bytes(packet.contents(), packet.contents() + packet.size()), m_options.compressHeaderSize);
        ++m_stats.rxCompressed;
        if (inner.empty())
            throw ProtocolError("sıkışık paket gövdesi boş");
        UnpackPacket(Packet::FromWire(inner.data(), inner.size()), out, depth + 1);
        return;
    }

    if (m_options.unpackBatch0x44 && packet.GetOpcode() == WIZ_CONTINOUS_PACKET)
    {
        // 1298 yığın paketi: [u16 total] ardından [u16 sub_size][sub_payload]...
        if (packet.size() < 2)
            throw ProtocolError("0x44 yığın başlığı eksik");
        uint16 total = 0;
        std::memcpy(&total, packet.contents(), 2);
        const size_t limit = std::min<size_t>(packet.size(), static_cast<size_t>(total) + 2);
        size_t pos = 2;
        while (pos + 2 <= limit)
        {
            uint16 subSize = 0;
            std::memcpy(&subSize, packet.contents() + pos, 2);
            pos += 2;
            if (subSize == 0 || pos + subSize > packet.size())
                throw ProtocolError("0x44 alt paket boyutu geçersiz");
            UnpackPacket(Packet::FromWire(packet.contents() + pos, subSize), out, depth + 1);
            pos += subSize;
        }
        return;
    }

    ApplyHandshake(packet);
    ++m_stats.rxFrames;
    out.push_back(std::move(packet));
}

bool GamePacketCodec::Decode(const uint8* data, size_t size, std::vector<Packet>& out)
{
    try
    {
        m_rx.insert(m_rx.end(), data, data + size);
        std::vector<Bytes> bodies;
        Deframe(m_rx, bodies);
        // Gövdeler sırayla çözülür: bir el sıkışmasının anahtarı sonraki gövdede kullanılır.
        for (const auto& body : bodies)
            UnpackPacket(DecodeBody(body), out, 0);
        return true;
    }
    catch (const std::exception& ex)
    {
        m_lastError = ex.what();
        return false;
    }
}

void GamePacketCodec::SetKey(const Bytes& raw)
{
    if (!raw.empty())
        Cryption::NormalizeKey(raw); // oturum durumu değişmeden önce doğrula
    m_key = raw;
    m_aesEnabled = !raw.empty();
}

void GamePacketCodec::SetLegacy(bool enabled, const Bytes& publicKey, const Bytes& privateKey)
{
    if (publicKey.size() != 8 || privateKey.size() != 8)
        throw ProtocolError("legacy anahtarları 8'er bayt olmalı");
    Bytes key(8);
    for (size_t i = 0; i < 8; ++i)
        key[i] = publicKey[i] ^ privateKey[i];
    m_legacyKey = std::move(key);
    m_legacyEnabled = enabled;
}

void GamePacketCodec::Reset()
{
    m_key.clear();
    m_rx.clear();
    m_aesEnabled = false;
    m_legacyEnabled = false;
    m_legacyKey = Cryption::LegacyPrivateKey();
    m_sequence = 0;
    m_legacySequence = 0;
    m_useSequence = true;
    m_handshake = {};
    m_stats = {};
    m_lastError.clear();
}

Bytes GamePacketCodec::EncodeBody(const Packet& packet)
{
    const bool nextUseSequence = packet.GetOpcode() == WIZ_VERSION_CHECK ? true : m_useSequence;
    uint8 sequence = m_sequence;
    uint32 legacySequence = m_legacySequence;

    Bytes plain;
    plain.reserve(packet.size() + 2);
    if (m_aesEnabled && nextUseSequence)
    {
        sequence = static_cast<uint8>(sequence + 1);
        if (sequence > 250)
            sequence = 1;
        plain.push_back(sequence);
    }
    plain.push_back(packet.GetOpcode());
    plain.insert(plain.end(), packet.contents(), packet.contents() + packet.size());

    if (m_legacyEnabled)
        plain = Cryption::LegacyTx(plain, m_legacyKey, ++legacySequence);

    Bytes body;
    if (m_aesEnabled)
    {
        Bytes encrypted = Cryption::Encrypt(m_key, plain);
        body.reserve(encrypted.size() + 1);
        body.push_back(1);
        body.insert(body.end(), encrypted.begin(), encrypted.end());
    }
    else
    {
        body = std::move(plain);
    }

    if (body.empty() || body.size() > MaxBody)
        throw ProtocolError("paket gövdesi 1..32767 bayt olmalı"); // sayaçlar ilerlemeden reddet

    m_sequence = sequence;
    m_legacySequence = legacySequence;
    m_useSequence = nextUseSequence;
    return body;
}

Packet GamePacketCodec::DecodeBody(const Bytes& body)
{
    if (body.empty() || body.size() > MaxBody)
        throw ProtocolError("gövde uzunluğu geçersiz");

    Bytes plain;
    if (m_aesEnabled)
    {
        plain = Cryption::DecodeAesBody(m_key, body, m_strictPadding);
        if (body[0] == 2)
            ++m_stats.rxEnc2;
        else
            ++m_stats.rxEnc1;
    }
    else
    {
        plain = body;
        ++m_stats.rxPlain;
    }

    if (m_legacyEnabled)
    {
        bool matched = false;
        plain = Cryption::LegacyRx(plain, m_legacyKey, matched);
        if (matched)
            ++m_stats.rxLegacyHeader;
        else
            ++m_stats.rxLegacyFallback;
    }

    for (size_t depth = 0; !plain.empty() && plain[0] == WIZ_COMPRESS_PACKET; ++depth)
    {
        if (depth >= 8)
            throw ProtocolError("iç içe sıkışık paket sınırı aşıldı");
        plain = Cryption::UnwrapCompressed(Bytes(plain.begin() + 1, plain.end()), m_options.compressHeaderSize);
        ++m_stats.rxCompressed;
    }
    if (plain.empty())
        throw ProtocolError("çözülen paket boş");

    return Packet::FromWire(plain.data(), plain.size());
}

void GamePacketCodec::ApplyHandshake(const Packet& packet)
{
    if (m_options.handshakeMode == CodecHandshakeMode::None)
        return;

    const uint8 opcode = packet.GetOpcode();
    if (m_options.handshakeMode == CodecHandshakeMode::JvCryption)
    {
        if (opcode != WIZ_VERSION_CHECK)
            return;
        // Klasik 1298/1299 WIZ_VERSION_CHECK yanıtı: [i16 serverVersion][i64 publicKey]
        if (packet.size() < 10)
            throw ProtocolError("JvCryption 2B yanıtı eksik (en az 10 bayt beklenir)");
        const uint8* p = packet.contents();
        HandshakeInfo info;
        info.kind = HandshakeInfo::Kind::VersionCheck;
        info.version = static_cast<int16>(p[0] | (uint16(p[1]) << 8));
        info.publicKey.assign(p + 2, p + 10);
        info.keyLength = 8;

        const Bytes& pubKey = m_options.staticPublicKey.size() == 8 ? m_options.staticPublicKey : info.publicKey;
        bool nonZero = false;
        for (uint8 b : pubKey)
            if (b != 0)
                nonZero = true;

        m_aesEnabled = false;
        m_key.clear();
        m_legacySequence = 0;
        if (nonZero)
            SetLegacy(true, pubKey, m_options.legacyPrivateKey);
        else
            m_legacyEnabled = false;
        m_handshake = std::move(info);
        ++m_stats.handshakes;
        return;
    }

    if (opcode != OP_KEY_REQ && opcode != WIZ_VERSION_CHECK)
        return;

    // F2: [keyLen u8][key]   2B: [mode u8][version i16][keyLen u8][key]
    const uint8* p = packet.contents();
    const size_t size = packet.size();
    const size_t keyAt = opcode == OP_KEY_REQ ? 1 : 4;
    if (size < keyAt)
        throw ProtocolError("F2/2B anahtar başlığı eksik");
    const size_t keyLength = p[keyAt - 1];
    if (keyLength > 32 || size - keyAt < keyLength)
        throw ProtocolError("el sıkışma anahtarı geçersiz/eksik");

    HandshakeInfo info;
    info.kind = opcode == OP_KEY_REQ ? HandshakeInfo::Kind::KeyRequest : HandshakeInfo::Kind::VersionCheck;
    info.keyLength = keyLength;
    if (opcode == WIZ_VERSION_CHECK)
    {
        info.mode = p[0];
        info.version = static_cast<int16>(p[1] | (uint16(p[2]) << 8));
    }

    SetKey(Bytes(p + keyAt, p + keyAt + keyLength));
    m_handshake = info;
    m_legacyEnabled = false;
    m_legacySequence = 0;
    m_legacyKey = m_options.legacyPrivateKey;
    if (opcode == OP_KEY_REQ)
        m_useSequence = false; // lobi: sıra numarası yok
    else
        m_sequence = 0;
    ++m_stats.handshakes;
}

Bytes GamePacketCodec::Frame(const Bytes& body)
{
    if (body.empty() || body.size() > MaxBody)
        throw ProtocolError("çerçeve gövdesi 1..32767 bayt olmalı");
    Bytes out;
    out.reserve(body.size() + 6);
    out.push_back(0xAA);
    out.push_back(0x55);
    out.push_back(static_cast<uint8>(body.size() & 0xFF));
    out.push_back(static_cast<uint8>(body.size() >> 8));
    out.insert(out.end(), body.begin(), body.end());
    out.push_back(0x55);
    out.push_back(0xAA);
    return out;
}

void GamePacketCodec::Deframe(Bytes& buffer, std::vector<Bytes>& out)
{
    size_t i = 0;
    while (i + 1 < buffer.size())
    {
        if (buffer[i] == 0xAA && buffer[i + 1] == 0x55)
        {
            if (buffer.size() - i < 4)
                break;
            size_t length = buffer[i + 2] | (static_cast<size_t>(buffer[i + 3]) << 8);
            if (length == 0 || length > MaxBody)
                throw ProtocolError("çerçeve uzunluğu geçersiz");
            if (i + 4 + length + 2 > buffer.size())
                break; // çerçeve henüz tam gelmedi
            if (buffer[i + 4 + length] != 0x55 || buffer[i + 5 + length] != 0xAA)
                throw ProtocolError("çerçeve sonu 55 AA değil");
            out.emplace_back(buffer.begin() + i + 4, buffer.begin() + i + 4 + length);
            i += 4 + length + 2;
        }
        else
        {
            ++i;
        }
    }
    if (i + 1 == buffer.size() && buffer[i] != 0xAA)
        ++i;
    buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(i));
}
