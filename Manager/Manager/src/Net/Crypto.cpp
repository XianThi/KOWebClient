#include "Net/Crypto.h"

#include <vector>

namespace
{
inline uint32_t RotateLeft(uint32_t value, int bits)
{
    return (value << bits) | (value >> (32 - bits));
}
} // namespace

std::array<uint8_t, 20> Sha1(const void* data, size_t size)
{
    uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;

    auto bytes = static_cast<const uint8_t*>(data);
    std::vector<uint8_t> message(bytes, bytes + size);
    uint64_t bitLength = static_cast<uint64_t>(size) * 8;
    message.push_back(0x80);
    while (message.size() % 64 != 56)
        message.push_back(0);
    for (int i = 7; i >= 0; --i)
        message.push_back(static_cast<uint8_t>(bitLength >> (i * 8)));

    for (size_t chunk = 0; chunk < message.size(); chunk += 64)
    {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
        {
            const uint8_t* p = &message[chunk + i * 4];
            w[i] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = RotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i)
        {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }

            uint32_t temp = RotateLeft(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = RotateLeft(b, 30);
            b = a;
            a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    std::array<uint8_t, 20> digest{};
    uint32_t parts[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i)
    {
        digest[i * 4 + 0] = static_cast<uint8_t>(parts[i] >> 24);
        digest[i * 4 + 1] = static_cast<uint8_t>(parts[i] >> 16);
        digest[i * 4 + 2] = static_cast<uint8_t>(parts[i] >> 8);
        digest[i * 4 + 3] = static_cast<uint8_t>(parts[i]);
    }
    return digest;
}

std::string Base64Encode(const void* data, size_t size)
{
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    auto bytes = static_cast<const uint8_t*>(data);

    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3)
    {
        uint32_t chunk = uint32_t(bytes[i]) << 16;
        if (i + 1 < size) chunk |= uint32_t(bytes[i + 1]) << 8;
        if (i + 2 < size) chunk |= uint32_t(bytes[i + 2]);

        out.push_back(table[(chunk >> 18) & 0x3F]);
        out.push_back(table[(chunk >> 12) & 0x3F]);
        out.push_back(i + 1 < size ? table[(chunk >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < size ? table[chunk & 0x3F] : '=');
    }
    return out;
}
