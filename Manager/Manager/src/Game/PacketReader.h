#pragma once

#include "Net/Packet.h"

#include <cstring>
#include <stdexcept>
#include <string>

// Katı paket okuyucu: taşmada istisna fırlatır. Okuyucular önce yerel değişkenlere okur, durumu paket
// tamamen çözüldükten sonra değiştirir; böylece yarım okunan paket durumu bozmaz.
class PacketReader
{
public:
    explicit PacketReader(const Packet& packet) : m_data(packet.contents()), m_size(packet.size()) {}

    template <typename T> T get()
    {
        if (sizeof(T) > m_size - m_pos)
            throw std::runtime_error("Paket " + std::to_string(m_pos) + ". byte'ta kesik");
        T value;
        std::memcpy(&value, m_data + m_pos, sizeof(T));
        m_pos += sizeof(T);
        return value;
    }
    void skip(size_t n)
    {
        if (n > m_size - m_pos)
            throw std::runtime_error("Paket " + std::to_string(m_pos) + ". byte'ta kesik");
        m_pos += n;
    }
    std::string string(size_t n)
    {
        if (n > m_size - m_pos)
            throw std::runtime_error("Geçersiz metin uzunluğu (" + std::to_string(m_pos) + ". byte)");
        std::string s(reinterpret_cast<const char*>(m_data + m_pos), n);
        m_pos += n;
        return s;
    }
    std::string string8() { return string(get<uint8>()); }
    std::string string16()
    {
        const int16 n = get<int16>();
        if (n < 0)
            throw std::runtime_error("Negatif metin uzunluğu");
        return string(size_t(n));
    }
    bool empty() const { return m_pos == m_size; }
    size_t position() const { return m_pos; }
    size_t remaining() const { return m_size - m_pos; }

private:
    const uint8* m_data;
    size_t m_size;
    size_t m_pos = 0;
};
