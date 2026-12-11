#include "Net/Packet.h"

std::string Packet::ToHex() const
{
    static const char* digits = "0123456789ABCDEF";
    std::string text;
    text.reserve(WireSize() * 3);
    auto push = [&](uint8 b) {
        if (!text.empty())
            text.push_back(' ');
        text.push_back(digits[b >> 4]);
        text.push_back(digits[b & 0x0F]);
    };
    push(m_opcode);
    for (size_t i = 0; i < size(); ++i)
        push(contents()[i]);
    return text;
}

bool Packet::FromHex(const std::string& hex, std::vector<uint8>& out)
{
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    out.clear();
    int high = -1;
    for (char c : hex)
    {
        if (c == ' ' || c == '-' || c == ':' || c == '\t')
            continue;
        int value = nibble(c);
        if (value < 0)
            return false;
        if (high < 0)
        {
            high = value;
        }
        else
        {
            out.push_back(static_cast<uint8>((high << 4) | value));
            high = -1;
        }
    }
    return high < 0;
}

void DefaultPacketFramer::Encode(const Packet& packet, std::vector<uint8>& out)
{
    if (packet.WireSize() > 0xFFFF)
        throw std::length_error("Paket boyutu 65535 byte'ı aşamaz");

    auto length = static_cast<uint16>(packet.WireSize());
    out.reserve(out.size() + length + 6);
    out.push_back(kHeader0);
    out.push_back(kHeader1);
    out.push_back(static_cast<uint8>(length & 0xFF));
    out.push_back(static_cast<uint8>(length >> 8));
    out.push_back(packet.GetOpcode());
    out.insert(out.end(), packet.contents(), packet.contents() + packet.size());
    out.push_back(kFooter0);
    out.push_back(kFooter1);
}

bool DefaultPacketFramer::Decode(const uint8* data, size_t size, std::vector<Packet>& out)
{
    m_buffer.insert(m_buffer.end(), data, data + size);

    size_t offset = 0;
    while (m_buffer.size() - offset >= 4)
    {
        const uint8* p = m_buffer.data() + offset;
        if (p[0] != kHeader0 || p[1] != kHeader1)
            return false;

        size_t length = static_cast<size_t>(p[2]) | (static_cast<size_t>(p[3]) << 8);
        if (length == 0) // opcode'suz paket olamaz
            return false;
        size_t total = 4 + length + 2;
        if (m_buffer.size() - offset < total)
            break;

        if (p[4 + length] != kFooter0 || p[5 + length] != kFooter1)
            return false;

        out.push_back(Packet::FromWire(p + 4, length));
        offset += total;
    }

    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}
