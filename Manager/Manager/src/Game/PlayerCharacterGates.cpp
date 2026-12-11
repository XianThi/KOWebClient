// ============================================================================
//  Gate / warp: Data.db NpcPosition'daki gate'ler (NpcType 5; EventId + ObjectId harita verisidir, sunucu göndermez).
//    TX WIZ_OBJECT_EVENT [olay u16][nesne u32]       gate'in 8 m içinde
//    RX WIZ_WARP_LIST 1  [1][sayı i16] n x [id i16][ad str16][açıklama str16][bölge i16][parametre i16][ücret u32]
//    TX WIZ_WARP_LIST    [olay u16][hedef u16]        RX WIZ_WARP_LIST 2 [2][durum u8](...) 1 başarılı
//  Işınlanma WIZ_ZONE_CHANGE / WIZ_WARP ile tamamlanır (eski WarpGate.cpp).
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/LoginPackets.h"
#include "Game/PacketReader.h"

#include <cmath>
#include <format>

namespace
{
constexpr int64_t kGateTimeoutMs = 10000;
constexpr float kGateRange = 7.5f; // istemci 8 m içinde açar
constexpr int kGateType = 5;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

std::string Text16(PacketReader& r)
{
    const int16 n = r.get<int16>();
    if (n < 0 || n > 1024)
        throw std::runtime_error("Geçersiz metin uzunluğu");
    return Cp1254ToUtf8(r.string(size_t(n)));
}

const char* WarpResultText(uint8 status)
{
    switch (status)
    {
    case 1: return "ışınlanıyor";
    case 2: return "seviye yetersiz";
    case 8: return "bekleme süresi";
    default: return "reddedildi";
    }
}
} // namespace

nlohmann::json PlayerCharacter::ActionGateGo(const nlohmann::json& args)
{
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    NavigationService* const nav = m_navService.load();
    const auto gates1298 = m_world.isKo1298 && nav ? nav->Gates("ko_1298") : nullptr;
    const auto& pool = (gates1298 && !gates1298->empty()) ? *gates1298 : GameData::Get().npcPositions;
    const uint32 id = args.value("id", 0u);
    const NpcPositionRow* gate = nullptr;
    if (id)
    {
        for (const auto& row : pool)
            if (row.id == id && row.type == kGateType)
            {
                gate = &row;
                break;
            }
        if (!gate && m_world.isKo1298)
            gate = GameData::Get().FindNpcPosition(id);
        if (!gate || gate->type != kGateType)
            throw std::runtime_error("Gate kaydı bulunamadı");
        if (gate->zone != m_world.zone)
            throw std::runtime_error(std::format("Gate başka haritada ({})", gate->zone));
    }
    else
    {
        // Bulunulan haritada karaktere en yakın gate (ulusu uyanlar ya da ortak olanlar)
        float nearest = 1e30f;
        for (const auto& row : pool)
            if (row.type == kGateType && row.zone == m_world.zone && (row.nation == 0 || row.nation == m_state.nation))
                if (const float d = Flat({row.x, row.y, row.z}, m_world.pos); d < nearest)
                {
                    nearest = d;
                    gate = &row;
                }
        if (!gate)
            throw std::runtime_error("Bu haritada kayıtlı gate yok");
    }
    m_gate = {};
    m_gate.positionId = gate->id;
    m_gate.eventId = gate->eventId;
    m_gate.objectId = gate->objectId;
    m_gate.gateName = gate->name;
    m_gate.x = gate->x;
    m_gate.y = gate->y;
    m_gate.z = gate->z;
    m_gate.autoWarp = int16(args.value("warpId", 0));
    m_gate.autoWarpName = args.value("warpName", std::string());
    const Position at{gate->x, gate->y, gate->z};
    if (Flat(at, m_world.pos) <= kGateRange)
        OpenGate();
    else
    {
        m_gate.approaching = true;
        m_gate.status = "gate'e gidiyor";
        const uint32 positionId = gate->id;
        // Gate / portal katıdır: merkeze değil çevresine (karaktere bakan yandan başlayıp 6, 4, 7 m halkalarda 16 yön)
        // rota aranır; rota sonu gate'i açma menzilinde olmalı (eski GateApproachDestinations / WithinGateInteractionRange)
        std::vector<Position> ring;
        const double facing = std::atan2(double(m_world.pos.z) - at.z, double(m_world.pos.x) - at.x);
        for (double radius : {6.0, 4.0, 7.0})
            for (int step = 0; step < 16; ++step)
            {
                const int offset = step == 0 ? 0 : (step % 2 ? (step + 1) / 2 : -step / 2);
                const double angle = facing + offset * 3.14159265358979323846 / 8.0;
                ring.push_back({float(at.x + radius * std::cos(angle)), at.y, float(at.z + radius * std::sin(angle))});
            }
        MoveToAny(std::move(ring), [at](const Position& end) { return Flat(end, at) <= kGateRange; }, "gate",
            [this, positionId](bool arrived, const std::string& reason) {
            if (m_gate.positionId != positionId)
                return;
            m_gate.approaching = false;
            if (arrived)
            {
                // Durduktan kısa süre sonra açılır (sunucu son konumu işlesin)
                m_gate.openAt = SteadyMs() + 300;
                m_gate.status = "gate'e varıldı, açılıyor";
            }
            else
                m_gate.status = "gate'e gidilemedi: " + reason;
            ++m_world.revision;
        });
    }
    ++m_world.revision;
    return GatesJson();
}

void PlayerCharacter::OpenGate()
{
    Packet p(WIZ_OBJECT_EVENT);
    if (m_world.isKo1298)
        p << int16(m_gate.eventId) << int16(m_gate.objectId); // 1298 (ingame.gd:19929): [eventId i16][npcId i16]
    else
        p << uint16(m_gate.eventId) << m_gate.objectId;
    SendGame(p);
    m_gate.waitingList = true;
    m_gate.waitUntil = SteadyMs() + kGateTimeoutMs;
    m_gate.unknown.clear();
    m_gate.status = std::format("gate açılıyor ({:.1f} m)", Flat({m_gate.x, m_gate.y, m_gate.z}, m_world.pos));
    LOG_INFO("[{}] Gate açılıyor: {} (olay {}, nesne {})", GetName(), m_gate.gateName, m_gate.eventId, m_gate.objectId);
}

void PlayerCharacter::RecvWarpList(Packet& packet)
{
    PacketReader r(packet);
    try
    {
        const uint8 sub = r.get<uint8>();
        if (sub == 1)
        {
            const int16 count = r.get<int16>();
            if (count < 0 || count > 512)
                throw std::runtime_error("Geçersiz warp sayısı");
            std::vector<GateRun::Entry> list;
            for (int n = 0; n < count; ++n)
            {
                GateRun::Entry e;
                e.id = r.get<int16>();
                e.name = Text16(r);
                e.description = Text16(r);
                e.zone = r.get<int16>();
                r.get<int16>(); // parametre / max_user
                e.cost = r.get<uint32>();
                if (m_world.isKo1298 && r.remaining() >= 6)
                    r.skip(6); // 1298 (ingame.gd:19959): hedef koordinatı [x i16][z i16][y i16]
                list.push_back(std::move(e));
            }
            m_gate.list = std::move(list);
            m_gate.waitingList = false;
            m_gate.status = std::format("{} hedef", m_gate.list.size());
            // Önceden verilen hedef (kimlik ya da ad) varsa otomatik seçilir
            for (const auto& e : m_gate.list)
                if ((m_gate.autoWarp && e.id == m_gate.autoWarp) || (!m_gate.autoWarpName.empty() && e.name == m_gate.autoWarpName))
                {
                    ActionWarpSelect({{"warpId", e.id}});
                    break;
                }
        }
        else if (sub == 2)
        {
            const uint8 status = r.get<uint8>();
            m_gate.waitingWarp = status == 1;
            m_gate.status = WarpResultText(status);
            if (status != 1)
                LOG_WARN("[{}] Işınlanma reddedildi (durum {})", GetName(), status);
        }
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Warp listesi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

nlohmann::json PlayerCharacter::ActionWarpSelect(const nlohmann::json& args)
{
    const int16 warpId = int16(args.value("warpId", 0));
    const auto it = std::find_if(m_gate.list.begin(), m_gate.list.end(), [&](const GateRun::Entry& e) { return e.id == warpId; });
    if (it == m_gate.list.end())
        throw std::runtime_error("Hedef açık gate listesinde yok");
    if (it->cost > m_state.coins)
        throw std::runtime_error(std::format("Noah yetmiyor ({} gerekli)", it->cost));
    Packet p(WIZ_WARP_LIST);
    if (m_world.isKo1298)
        p << warpId; // 1298 (ingame.gd:19992): sadece [warpId i16]
    else
        p << uint16(m_gate.eventId) << uint16(warpId);
    SendGame(p);
    m_gate.waitingWarp = true;
    m_gate.waitUntil = SteadyMs() + 40000; // varış en fazla 40 sn
    m_gate.status = "ışınlanıyor: " + it->name;
    LOG_INFO("[{}] Işınlanma: {}", GetName(), it->name);
    ++m_world.revision;
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionGateClose(const nlohmann::json&)
{
    if (m_motion.owner == "gate")
        StopMoving(true, "gate");
    m_gate = {};
    ++m_world.revision;
    return {{"closed", true}};
}

void PlayerCharacter::TickGates(int64_t now)
{
    if (m_gate.openAt && now >= m_gate.openAt && !IsMoving())
    {
        m_gate.openAt = 0;
        OpenGate();
        ++m_world.revision;
    }
    if ((m_gate.waitingList || m_gate.waitingWarp) && now > m_gate.waitUntil)
    {
        std::string seen;
        for (const auto& u : m_gate.unknown)
            seen += (seen.empty() ? "" : " | ") + u;
        // Başka ulusun gate'i (ör. El Morad karakterle Karus Portal) sunucuca yanıtsız bırakılır
        const NpcPositionRow* row = GameData::Get().FindNpcPosition(m_gate.positionId);
        const bool foreign = row && row->nation != 0 && row->nation != m_state.nation;
        const std::string silent = foreign ? "gate yanıt vermedi (başka ulusun gate'i)" : "gate yanıt vermedi";
        m_gate.status = m_gate.waitingList ? (seen.empty() ? silent : silent + "; gelen tanınmayan paketler: " + seen)
                                           : "ışınlanma tamamlanmadı";
        LOG_WARN("[{}] {}: {}", GetName(), m_gate.gateName, m_gate.status);
        m_gate.waitingList = m_gate.waitingWarp = false;
        ++m_world.revision;
    }
}

nlohmann::json PlayerCharacter::GatesJson() const
{
    auto list = nlohmann::json::array();
    for (const auto& e : m_gate.list)
    {
        const auto& names = GameData::Get().warpNames;
        list.push_back({{"id", e.id}, {"name", e.name.empty() && names.contains(uint32(e.id)) ? names.at(uint32(e.id)) : e.name},
            {"description", e.description}, {"zone", e.zone}, {"cost", e.cost}});
    }
    return {{"gate", {{"positionId", m_gate.positionId}, {"name", m_gate.gateName}, {"status", m_gate.status},
                         {"busy", m_gate.approaching || m_gate.waitingList || m_gate.waitingWarp}, {"list", std::move(list)}}}};
}
