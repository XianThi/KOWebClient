#pragma once

#include "Net/Packet.h"

#include <array>
#include <functional>

// Opcode -> işleyici tablosu. Her opcode'un tek sahibi vardır; paket sırayla tüm okuyuculara sunulmaz.
// Kurulum karakter oluşturulurken yapılır, sonra yalnızca okunur (strand üzerinde).
class GamePacketRouter
{
public:
    using Handler = std::function<void(Packet&)>;

    void On(uint8 opcode, Handler handler) { m_handlers[opcode] = std::move(handler); }

    // İşleyicisi yoksa false döner
    bool Route(Packet& packet) const
    {
        const auto& handler = m_handlers[packet.GetOpcode()];
        if (!handler)
            return false;
        handler(packet);
        return true;
    }

private:
    std::array<Handler, 256> m_handlers{};
};
