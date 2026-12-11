#pragma once

#include "Net/ByteBuffer.h"
#include "Net/GamePacketOpcodes.h"

#include <string>
#include <vector>

// Sunucudaki Packet'in (src/shared/Packet.h) Manager uyarlaması.
// Opcode buffer'ın içinde değil ayrı tutulur; ByteBuffer yalnızca opcode'dan sonraki veriyi içerir.
// Hatta: [opcode][veri...] — opcode'u framer yazar/ayırır.
//
//   Packet result(WIZ_LOGIN);
//   result << uint8(1) << std::string("abc");
//   SendGame(result);
//
//   uint8 sonuc; std::string ad;
//   packet >> sonuc >> ad;
class Packet : public ByteBuffer
{
public:
    Packet() : ByteBuffer(), m_opcode(0) {}
    explicit Packet(uint8 opcode) : ByteBuffer(4096), m_opcode(opcode) {}
    Packet(uint8 opcode, size_t res) : ByteBuffer(res), m_opcode(opcode) {}
    Packet(const Packet& packet) = default;
    Packet(Packet&& packet) noexcept = default;
    Packet& operator=(const Packet&) = default;
    Packet& operator=(Packet&&) noexcept = default;
    Packet(uint8 opcode, uint8 subOpcode) : m_opcode(opcode)
    {
        append(&subOpcode, 1);
    }

    // Hattan gelen gövde: ilk byte opcode, kalanı veri (okuma konumu verinin başında).
    static Packet FromWire(const uint8* data, size_t size)
    {
        Packet packet(size > 0 ? data[0] : uint8(0), size);
        if (size > 1)
            packet.append(data + 1, size - 1);
        return packet;
    }

    //! Clear packet and set opcode all in one mighty blow
    void Initialize(uint8 opcode)
    {
        clear();
        m_opcode = opcode;
    }

    uint8 GetOpcode() const { return m_opcode; }
    void SetOpcode(uint8 opcode) { m_opcode = opcode; }

    // Opcode dahil hattaki boyut.
    size_t WireSize() const { return size() + 1; }

    // Opcode dahil hex döküm: "0C 01 03 00 61 62 63"
    std::string ToHex() const;
    static bool FromHex(const std::string& hex, std::vector<uint8>& out);

protected:
    uint8 m_opcode;
};

// TCP byte akışını paketlere bölen / paketleri akışa çeviren katman.
// Şifreleme vb. gerekirse SocketHolder::CreateFramer override edilerek farklı bir framer verilebilir.
class IPacketFramer
{
public:
    virtual ~IPacketFramer() = default;
    virtual void Encode(const Packet& packet, std::vector<uint8>& out) = 0;
    // Gelen ham veriyi biriktirir, tamamlanan paketleri out'a ekler. Protokol hatasında false döner.
    virtual bool Decode(const uint8* data, size_t size, std::vector<Packet>& out) = 0;
    // Decode false döndüğünde sebebi (loglanır).
    virtual std::string LastError() const { return {}; }
};

// Varsayılan çerçeve: AA 55 | uint16 uzunluk | opcode | veri | 55 AA  (uzunluk = 1 + veri boyutu)
class DefaultPacketFramer : public IPacketFramer
{
public:
    static constexpr uint8 kHeader0 = 0xAA;
    static constexpr uint8 kHeader1 = 0x55;
    static constexpr uint8 kFooter0 = 0x55;
    static constexpr uint8 kFooter1 = 0xAA;

    void Encode(const Packet& packet, std::vector<uint8>& out) override;
    bool Decode(const uint8* data, size_t size, std::vector<Packet>& out) override;

private:
    std::vector<uint8> m_buffer;
};
