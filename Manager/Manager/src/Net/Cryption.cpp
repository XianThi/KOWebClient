#include "Net/Cryption.h"

#include <cstring>

// ENC2: paket başına CBC IV (istemci exe VA 01002FA8)
static const uint8 kStaticIv[16] = {0x32, 0x4E, 0xAA, 0x58, 0xBC, 0xB3, 0xAE, 0xE3,
                                    0x6B, 0xC7, 0x4C, 0x56, 0x36, 0x47, 0x34, 0xF2};

// PW-TOKEN bit permütasyon tablosu ve alfabesi (exe sub_6FD530)
static const int kTokenPermutation[32] = {26, 31, 17, 10, 30, 16, 24, 2,  29, 8,  20, 15, 28, 11, 13, 4,
                                          19, 23, 0,  12, 14, 27, 6,  18, 21, 3,  9,  7,  22, 1,  25, 5};
static const char kTokenAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

// ------------------------------------------------------------------------------------------------
// AES-128/192/256 (harici kütüphane gerektirmez)
// ------------------------------------------------------------------------------------------------

struct AesTables
{
    uint8 sbox[256];
    uint8 inv[256];

    AesTables()
    {
        uint8 p = 1, q = 1;
        do // GF(2^8) üzerinde çarpımsal ters + affine dönüşüm
        {
            p = static_cast<uint8>(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
            q ^= static_cast<uint8>(q << 1);
            q ^= static_cast<uint8>(q << 2);
            q ^= static_cast<uint8>(q << 4);
            if (q & 0x80)
                q ^= 0x09;
            auto rotl = [](uint8 x, int n) { return static_cast<uint8>((x << n) | (x >> (8 - n))); };
            uint8 x = static_cast<uint8>(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4));
            sbox[p] = static_cast<uint8>(x ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; ++i)
            inv[sbox[i]] = static_cast<uint8>(i);
    }
};

static const AesTables& Tables()
{
    static const AesTables tables;
    return tables;
}

static uint8 GaloisMul(uint8 a, uint8 b)
{
    uint8 r = 0;
    while (b)
    {
        if (b & 1)
            r ^= a;
        a = static_cast<uint8>((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
        b >>= 1;
    }
    return r;
}

class Aes
{
public:
    explicit Aes(const Bytes& key) : m_rounds(static_cast<int>(key.size() / 4) + 6)
    {
        const AesTables& t = Tables();
        uint8 expanded[240]{};
        std::memcpy(expanded, key.data(), key.size());
        size_t used = key.size();
        uint8 rcon = 1;
        while (used < static_cast<size_t>(16 * (m_rounds + 1)))
        {
            uint8 w[4];
            std::memcpy(w, expanded + used - 4, 4);
            if (used % key.size() == 0)
            {
                const uint8 first = w[0];
                w[0] = t.sbox[w[1]] ^ rcon;
                w[1] = t.sbox[w[2]];
                w[2] = t.sbox[w[3]];
                w[3] = t.sbox[first];
                rcon = static_cast<uint8>((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
            }
            else if (key.size() == 32 && used % key.size() == 16)
            {
                for (auto& v : w)
                    v = t.sbox[v];
            }
            for (int i = 0; i < 4; ++i, ++used)
                expanded[used] = expanded[used - key.size()] ^ w[i];
        }
        std::memcpy(m_roundKeys, expanded, 16 * (m_rounds + 1));
    }

    void EncryptBlock(uint8* s) const
    {
        const AesTables& t = Tables();
        AddKey(s, m_roundKeys[0]);
        for (int r = 1; r <= m_rounds; ++r)
        {
            uint8 tmp[16];
            for (int c = 0; c < 4; ++c)
                for (int row = 0; row < 4; ++row)
                    tmp[row + 4 * c] = t.sbox[s[row + 4 * ((c + row) & 3)]]; // SubBytes + ShiftRows
            if (r < m_rounds)
            {
                for (int c = 0; c < 4; ++c)
                {
                    const uint8* a = tmp + 4 * c;
                    uint8 b0 = a[0], b1 = a[1], b2 = a[2], b3 = a[3];
                    s[4 * c + 0] = GaloisMul(b0, 2) ^ GaloisMul(b1, 3) ^ b2 ^ b3;
                    s[4 * c + 1] = b0 ^ GaloisMul(b1, 2) ^ GaloisMul(b2, 3) ^ b3;
                    s[4 * c + 2] = b0 ^ b1 ^ GaloisMul(b2, 2) ^ GaloisMul(b3, 3);
                    s[4 * c + 3] = GaloisMul(b0, 3) ^ b1 ^ b2 ^ GaloisMul(b3, 2);
                }
            }
            else
            {
                std::memcpy(s, tmp, 16);
            }
            AddKey(s, m_roundKeys[r]);
        }
    }

    void DecryptBlock(uint8* s) const
    {
        const AesTables& t = Tables();
        AddKey(s, m_roundKeys[m_rounds]);
        for (int r = m_rounds - 1; r >= 0; --r)
        {
            uint8 tmp[16];
            for (int c = 0; c < 4; ++c)
                for (int row = 0; row < 4; ++row)
                    tmp[row + 4 * ((c + row) & 3)] = t.inv[s[row + 4 * c]]; // InvShiftRows + InvSubBytes
            AddKey(tmp, m_roundKeys[r]);
            if (r > 0)
            {
                for (int c = 0; c < 4; ++c)
                {
                    const uint8* a = tmp + 4 * c;
                    uint8 b0 = a[0], b1 = a[1], b2 = a[2], b3 = a[3];
                    s[4 * c + 0] = GaloisMul(b0, 14) ^ GaloisMul(b1, 11) ^ GaloisMul(b2, 13) ^ GaloisMul(b3, 9);
                    s[4 * c + 1] = GaloisMul(b0, 9) ^ GaloisMul(b1, 14) ^ GaloisMul(b2, 11) ^ GaloisMul(b3, 13);
                    s[4 * c + 2] = GaloisMul(b0, 13) ^ GaloisMul(b1, 9) ^ GaloisMul(b2, 14) ^ GaloisMul(b3, 11);
                    s[4 * c + 3] = GaloisMul(b0, 11) ^ GaloisMul(b1, 13) ^ GaloisMul(b2, 9) ^ GaloisMul(b3, 14);
                }
            }
            else
            {
                std::memcpy(s, tmp, 16);
            }
        }
    }

private:
    static void AddKey(uint8* s, const uint8* k)
    {
        for (int i = 0; i < 16; ++i)
            s[i] ^= k[i];
    }

    uint8 m_roundKeys[15][16]{};
    int m_rounds;
};

Bytes Cryption::NormalizeKey(const Bytes& raw)
{
    if (raw.empty() || raw.size() > 32)
        throw CryptoError(-12, "anahtar uzunluğu 1..32 olmalı");
    Bytes out(raw);
    out.resize(raw.size() <= 16 ? 16 : raw.size() <= 24 ? 24 : 32, 0);
    return out;
}

const Bytes& Cryption::Enc2Key()
{
    // Seçici 02 sabit anahtarı (exe VA 006FFBBE..006FFBD3)
    static const Bytes key{0x87, 0x1F, 0xE5, 0x23, 0x78, 0xA1, 0x88, 0xAD, 0x22, 0xCF, 0x5E, 0xAA, 0x5B, 0x18, 0x1E, 0x67};
    return key;
}

Bytes Cryption::Encrypt(const Bytes& key, const Bytes& data)
{
    Aes aes(NormalizeKey(key));
    const size_t padLen = 16 - data.size() % 16; // PKCS7: her zaman 1..16 bayt
    Bytes out(data);
    out.insert(out.end(), padLen, static_cast<uint8>(padLen));

    uint8 prev[16];
    std::memcpy(prev, kStaticIv, 16);
    for (size_t i = 0; i < out.size(); i += 16)
    {
        for (int k = 0; k < 16; ++k)
            out[i + k] ^= prev[k];
        aes.EncryptBlock(&out[i]);
        std::memcpy(prev, &out[i], 16);
    }
    return out;
}

Bytes Cryption::Decrypt(const Bytes& key, const uint8* data, size_t size, bool strictPadding)
{
    if (size == 0 || size % 16 != 0)
        throw CryptoError(-24, "AES girdisi tam bloklardan oluşmalı");

    Aes aes(NormalizeKey(key));
    Bytes out(data, data + size);
    uint8 prev[16], cur[16];
    std::memcpy(prev, kStaticIv, 16);
    for (size_t i = 0; i < size; i += 16)
    {
        std::memcpy(cur, &out[i], 16);
        aes.DecryptBlock(&out[i]);
        for (int k = 0; k < 16; ++k)
            out[i + k] ^= prev[k];
        std::memcpy(prev, cur, 16);
    }

    const uint8 pad = out.back();
    if (pad > 16)
        throw CryptoError(-25, "son dolgu baytı 16'dan büyük");
    bool matches = pad != 0;
    for (size_t k = out.size() - pad; k < out.size(); ++k)
        matches = matches && out[k] == pad;
    // Native istemci dolguyu esnek okur (exe VA 006FFDA4..006FFE52)
    if (strictPadding && !matches)
        throw CryptoError(-25, "PKCS7 dolgusu geçersiz");
    if (matches)
        out.resize(out.size() - pad);
    return out;
}

Bytes Cryption::DecodeAesBody(const Bytes& sessionKey, const Bytes& body, bool strictPadding)
{
    if (body.size() < 17 || body.size() % 16 != 1)
        throw CryptoError(-24, "AES gövdesi 1 + 16*k bayt olmalı");
    if (body[0] != 1 && body[0] != 2)
        throw CryptoError(-26, "bilinmeyen AES anahtar seçicisi");
    if (body[0] == 1 && sessionKey.empty())
        throw CryptoError(-12, "oturum anahtarı yok");
    return Decrypt(body[0] == 2 ? Enc2Key() : sessionKey, body.data() + 1, body.size() - 1, strictPadding);
}

// ------------------------------------------------------------------------------------------------
// Legacy XOR
// ------------------------------------------------------------------------------------------------

const Bytes& Cryption::LegacyPrivateKey()
{
    static const Bytes key{0x66, 0x89, 0x12, 0x20, 0x01, 0x50, 0x07, 0x12};
    return key;
}

Bytes Cryption::LegacyXor(const Bytes& data, const Bytes& key)
{
    if (key.size() != 8)
        throw ProtocolError("legacy anahtarı 8 bayt olmalı");
    Bytes out(data);
    uint32 state = 0x86D;
    const uint8 salt = static_cast<uint8>(data.size() * 0x9D);
    for (size_t i = 0; i < data.size(); ++i)
    {
        out[i] ^= key[i & 7] ^ static_cast<uint8>(state >> 8) ^ salt;
        state *= 0x87B;
    }
    return out;
}

Bytes Cryption::LegacyTx(const Bytes& data, const Bytes& key, uint32 sequence)
{
    ByteBuffer plain(data.size() + 8);
    plain << sequence;
    plain.append(data.data(), data.size());

    uint32 crc = 0xFFFFFFFF;
    for (size_t i = 0; i < plain.size(); ++i)
    {
        crc ^= plain.contents()[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0u);
    }
    plain << crc; // native: son XOR yapılmayan ham CRC

    return LegacyXor(Bytes(plain.contents(), plain.contents() + plain.size()), key);
}

Bytes Cryption::LegacyRx(const Bytes& data, const Bytes& key, bool& matched)
{
    Bytes plain = LegacyXor(data, key);
    matched = plain.size() >= 2 && plain[0] == 0xFC && plain[1] == 0x1E;
    if (!matched)
        return data;
    if (plain.size() < 5)
        throw ProtocolError("legacy FC1E başlığı eksik");
    return Bytes(plain.begin() + 5, plain.end());
}

// ------------------------------------------------------------------------------------------------
// LZF (0x42 WIZ_COMPRESS_PACKET)
// ------------------------------------------------------------------------------------------------

Bytes Cryption::LzfDecompress(const uint8* d, size_t n, size_t outSize)
{
    if (outSize > MaxExpanded)
        throw ProtocolError("LZF çıktısı 8 MB sınırını aşıyor");

    Bytes out;
    out.reserve(outSize);
    size_t i = 0;
    while (i < n)
    {
        unsigned ctrl = d[i++];
        if (ctrl < 32) // literal
        {
            size_t len = ctrl + 1;
            if (len > n - i || len > outSize - out.size())
                throw ProtocolError("LZF literal eksik/taşan");
            out.insert(out.end(), d + i, d + i + len);
            i += len;
        }
        else // geri referans
        {
            size_t len = ctrl >> 5;
            long ref = static_cast<long>(out.size()) - static_cast<long>((ctrl & 0x1F) << 8) - 1;
            if (len == 7)
            {
                if (i >= n)
                    throw ProtocolError("LZF uzun uzunluk eksik");
                len += d[i++];
            }
            if (i >= n)
                throw ProtocolError("LZF mesafe eksik");
            ref -= d[i++];
            if (ref < 0 || len + 2 > outSize - out.size())
                throw ProtocolError("LZF geri referansı geçersiz");
            for (size_t k = 0; k < len + 2; ++k)
            {
                uint8 v = out[static_cast<size_t>(ref)]; // push_back öncesi kopyala
                out.push_back(v);
                ++ref;
            }
        }
    }
    if (out.size() != outSize)
        throw ProtocolError("LZF çıktı uzunluğu uyuşmuyor");
    return out;
}

Bytes Cryption::UnwrapCompressed(const Bytes& payload, uint8 headerSize)
{
    if (headerSize == 8)
    {
        if (payload.size() < 8)
            throw ProtocolError("0x42 (8B) başlığı eksik");
        uint16 compressedSize = 0, originalSize = 0;
        std::memcpy(&compressedSize, payload.data(), 2);
        std::memcpy(&originalSize, payload.data() + 2, 2);
        if (compressedSize > payload.size() - 8)
            throw ProtocolError("0x42 (8B) sıkışık uzunluk uyuşmuyor");
        return LzfDecompress(payload.data() + 8, compressedSize, originalSize);
    }
    if (payload.size() < 12)
        throw ProtocolError("0x42 başlığı eksik");
    uint32 compressedSize, originalSize;
    std::memcpy(&compressedSize, payload.data(), 4); // little-endian
    std::memcpy(&originalSize, payload.data() + 4, 4);
    if (compressedSize != payload.size() - 12)
        throw ProtocolError("0x42 sıkışık uzunluk uyuşmuyor");
    return LzfDecompress(payload.data() + 12, compressedSize, originalSize);
}

// ------------------------------------------------------------------------------------------------
// PW-TOKEN
// ------------------------------------------------------------------------------------------------

std::string Cryption::MakePasswordToken(const std::string& password)
{
    Bytes buf(password.begin(), password.end());
    buf.insert(buf.end(), 8, 0);
    std::string out;
    for (size_t o = 0; o < password.size(); o += 4)
    {
        uint64 x = static_cast<uint64>(buf[o]) | static_cast<uint64>(buf[o + 1]) << 8 |
                   static_cast<uint64>(buf[o + 2]) << 16 | static_cast<uint64>(buf[o + 3]) << 24;
        uint32 t = static_cast<uint32>(x + 1000); // native uint32 taşması
        uint64 v8 = 0;
        for (int i = 0; t && i < 32; ++i, t >>= 1)
            if (t & 1)
                v8 += 1ULL << kTokenPermutation[i];
        for (int k = 0; k < 7; ++k)
        {
            out.push_back(kTokenAlphabet[v8 % 36]);
            v8 /= 36;
        }
    }
    return out;
}
