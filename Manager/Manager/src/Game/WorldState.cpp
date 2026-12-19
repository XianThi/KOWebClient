#include "Game/WorldState.h"
#include "Data/GameData.h"
#include "Game/LoginPackets.h"
#include "Game/PacketReader.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace
{
using Reader = PacketReader;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Tel koordinatı: x/z işaretsiz, y işaretli 16 bit, onda bir metre
Position ReadPosition(Reader& r)
{
    Position p;
    p.x = r.get<uint16>() / 10.f;
    p.z = r.get<uint16>() / 10.f;
    p.y = r.get<int16>() / 10.f;
    return p;
}

int16 ReadCount(Reader& r, int16 max, const char* what)
{
    const int16 count = r.get<int16>();
    if (count < 0 || count > max)
        throw std::runtime_error(std::string("Geçersiz ") + what + " sayısı");
    return count;
}

// Oyuncu kaydı (CGameProcMain user in, 0x008422C0). Toplu kayıtlar art arda geldiğinden kaydın tamamı okunur;
// yalnızca kimlik/konum/sınıf alanları saklanır.
UserActor ReadUser(Reader& r, uint16 zone)
{
    const uint8 format = r.get<uint8>();
    if (format > 1)
        throw std::runtime_error("Bilinmeyen oyuncu görünüm biçimi");
    UserActor u;
    u.id = r.get<uint32>();
    u.name = Cp1254ToUtf8(r.string8());
    u.nation = r.get<uint8>();
    r.skip(1 + 2); // 6C8, bölge görünümü
    u.clanId = r.get<int16>();
    u.fame = r.get<uint8>();
    r.skip(2); // allianceId
    u.clan = Cp1254ToUtf8(r.string8());
    u.clanGrade = r.get<uint8>();
    r.skip(1); // clanRanking
    u.clanMarkVersion = r.get<int16>();
    r.skip(2 + 4 + 1); // capeId, capeColor, clanFlag
    u.level = r.get<uint8>();
    u.race = r.get<uint8>();
    u.classId = r.get<int16>();
    u.pos = ReadPosition(r);
    r.skip(1 + 4);                        // yüz, saç
    const uint8 status = r.get<uint8>();  // 1 ayakta, 2 oturuyor, 3 ölü
    u.sitting = status == 2;
    u.dead = status == 3;
    r.skip(1);                            // 2A4
    u.transformModel = r.get<uint32>();   // 2A0
    r.skip(1);                            // 29C
    u.authority = r.get<uint8>();
    r.skip(1 + 1 + 1 + 1 + 1);            // D40, 290, 36C, 678, 778
    r.skip(2 + 1 + 1);                    // yön, 288, 72C
    u.nationalRank = r.get<uint8>();
    u.nationalRankType = r.get<uint8>();
    r.skip(1 + 1);                        // D48, D49
    // Görsel ekipman kayıtları (u32 eşya, i16 dayanıklılık, u8 bayrak). Biçim 1 ve bu bölgelerde yalnızca eller gelir.
    auto visual = [&]() {
        UserActor::VisibleItem item;
        item.id = r.get<uint32>();
        item.durability = r.get<int16>();
        item.flag = r.get<uint8>();
        return item;
    };
    const bool compactZone = zone == 37 || zone == 38 || zone == 39 || zone == 76;
    if (format == 1)
    {
        u.equipment[6] = visual();
        u.equipment[7] = visual();
    }
    else if (compactZone)
    {
        u.equipment[7] = visual();
        u.equipment[6] = visual();
    }
    else
        for (auto& item : u.equipment)
            item = visual();
    if (!compactZone)
        for (auto& item : u.cosmetics)
            item = visual();
    r.skip(2 + 4 + 1 + 4 + 1 + 1 + 1 + 1);
    u.coverTitle = r.get<uint16>(); // 344
    r.skip(4 + 1 + 1 + 1);
    return u;
}

// NPC kaydı (CGameProcMain NPC in, 0x0083E450)
NpcActor ReadNpc(Reader& r)
{
    NpcActor n;
    n.id = r.get<uint32>();
    n.ssid = static_cast<uint16>(r.get<int16>());
    n.kind = r.get<uint8>();
    r.skip(2 + 4); // model, model varyantı
    n.type = r.get<uint8>();
    r.skip(4); // silah
    const int16 size = r.get<int16>();
    n.size = size > 0 ? size / 100.f : 1.f;
    r.skip(4 + 4); // kalkan, görünüm
    if (n.type == 15)
    {
        r.string8(); // önek
        n.name = Cp1254ToUtf8(r.string8());
        r.skip(4); // ad rengi
    }
    n.nation = r.get<uint8>();
    n.level = r.get<uint8>();
    n.pos = ReadPosition(r);
    r.skip(4 + 1); // durum, kapı durumu
    const int16 sg = r.get<int16>();
    n.sellingGroup = sg > 0 ? uint32(sg) : 0;
    r.skip(2 + 1 + 1); // silah modeli, görünüm bayrağı, olay bayrağı
    if (n.type == 178)
        r.skip(2); // dikey kayma
    if (n.type >= 82 && n.type <= 87)
    {
        const int16 nameLength = r.get<int16>();
        if (nameLength < 0)
            throw std::runtime_error("Negatif özel NPC ad uzunluğu");
        if (nameLength)
            r.skip(size_t(nameLength) + 1 + 2 + 1 + 8 * 4);
    }
    if (n.type != 15)
        n.name = GameData::Get().ActorName(n.IsMonster(), n.ssid);
    return n;
}

// 1298 oyuncu kaydı (KnightOnline-Godot net/entity_reader.gd read_user)
UserActor ReadUser1298(Reader& r)
{
    UserActor u;
    u.id = r.get<uint16>();
    u.name = Cp1254ToUtf8(r.string8());
    u.nation = r.get<uint8>();
    u.clanId = r.get<int16>();
    u.fame = r.get<uint8>();
    r.skip(2); // alliance
    u.clan = Cp1254ToUtf8(r.string8());
    u.clanGrade = r.get<uint8>();
    r.skip(1); // clanRanking
    u.clanMarkVersion = r.get<int16>();
    r.skip(2); // cape
    u.level = r.get<uint8>();
    u.race = r.get<uint8>();
    u.classId = r.get<int16>();
    u.pos = ReadPosition(r);
    r.skip(1 + 1); // yüz, saç
    const uint8 status = r.get<uint8>(); // 1 ayakta, 2 oturuyor, 3 ölü
    u.sitting = status == 2;
    u.dead = status == 3;
    const uint32 abnormal = r.get<uint32>();
    u.blinking = abnormal == 4;
    r.skip(1); // needParty
    u.authority = r.get<uint8>();
    r.skip(1); // partyLeader
    u.invisible = r.get<uint8>() != 0;
    r.skip(2 + 1 + 1); // yön, chicken, rank
    u.nationalRank = r.get<uint8>();     // knights_rank
    u.nationalRankType = r.get<uint8>(); // personal_rank
    for (auto& item : u.equipment)
    {
        item.id = r.get<uint32>();
        item.durability = r.get<int16>();
        item.flag = r.get<uint8>();
    }
    const int16 transformId = r.get<int16>();
    u.transformModel = transformId > 0 ? uint32(transformId) : 0;
    r.skip(1); // transformSize
    const uint8 merchant = r.get<uint8>();
    if (merchant & 1) // MERCHANT_INFO_OPEN
    {
        u.merchantOpen = true;
        u.merchantBuying = (merchant & 4) != 0; // MERCHANT_INFO_BUYING
        u.merchantTitle = Cp1254ToUtf8(r.string8());
        for (size_t i = 0; i < 4; ++i)
        {
            u.merchantVitrine[i] = r.get<uint32>();
            r.get<int32>(); // price
        }
        if (merchant & 2) // MERCHANT_INFO_DIRECTION
            r.skip(2);
    }
    return u;
}

// 1298 NPC kaydı (KnightOnline-Godot net/entity_reader.gd read_npc)
NpcActor ReadNpc1298(Reader& r)
{
    NpcActor n;
    n.id = r.get<uint16>();
    n.ssid = static_cast<uint16>(r.get<int16>());
    n.type = r.get<uint8>();
    n.kind = n.type < 10 ? 1 : 2; // 1298: 0..9 yaratık (NPC_MONSTER..NPC_REFUGEE-1)
    n.sellingGroup = r.get<uint32>();
    const int16 size = r.get<int16>();
    n.size = size > 0 ? size / 100.f : 1.f;
    r.skip(4 + 4); // weapon1, weapon2
    n.name = Cp1254ToUtf8(r.string8());
    n.nation = r.get<uint8>();
    n.level = r.get<uint8>();
    n.pos = ReadPosition(r);
    r.skip(4); // gate_open
    n.objectType = r.get<uint8>();
    const uint16 bossFlags = r.get<uint16>();
    n.boss = (bossFlags & 1) != 0;
    r.skip(2 + 1); // unknown, direction
    if (n.nation != 0)
        n.kind = 2; // 1298: nation > 0 dost/şehir NPC'sidir (canavarlarda nation == 0)
    if (n.name.empty())
        n.name = GameData::Get().ActorName(n.IsMonster(), n.ssid);
    return n;
}

void AddUnique(std::vector<uint32>& list, uint32 id)
{
    if (std::find(list.begin(), list.end(), id) == list.end())
        list.push_back(id);
}

void RemoveKnown(std::vector<uint32>& pending, const auto& known)
{
    std::erase_if(pending, [&](uint32 id) { return known.contains(id); });
}

nlohmann::json PositionJson(const Position& p)
{
    auto round1 = [](float v) { return std::round(v * 10.f) / 10.f; };
    return nlohmann::json::array({round1(p.x), round1(p.y), round1(p.z)});
}

std::string ZoneLabel(uint16 zone)
{
    // ZoneInfo kimlikleri çoğunlukla tel bölgesinin onda biri ölçeğinde (21 -> 210 Moradon)
    const auto& data = GameData::Get();
    std::string name = data.ZoneName(zone * 10);
    if (name.empty())
        name = data.ZoneName(zone);
    return name;
}
} // namespace

const std::vector<uint8>& WorldState::Opcodes()
{
    static const std::vector<uint8> opcodes = {
        WIZ_MYINFO, WIZ_USER_INOUT, WIZ_REQ_USERIN, WIZ_NPC_INOUT, WIZ_REQ_NPCIN, WIZ_NPC_MOVE, WIZ_MOVE,
        WIZ_REGIONCHANGE, WIZ_NPC_REGION, WIZ_WARP, WIZ_ZONE_CHANGE, WIZ_DEAD, WIZ_REGENE, WIZ_TARGET_HP,
        WIZ_MAGIC_PROCESS, WIZ_ATTACK, WIZ_STATE_CHANGE,
    };
    return opcodes;
}

void WorldState::Reset(uint32 self, uint16 zoneId, Position at)
{
    const uint64 nextRevision = revision + 1;
    // Düşmanlık modu korunur: WIZ_ZONEABILITY 1 bölge geçişinden önce de gelebilir; yeni paket gelince güncellenir
    const int16 ability = zoneAbility;
    const bool ko1298 = isKo1298;
    *this = WorldState{};
    isKo1298 = ko1298;
    zoneAbility = ability;
    selfId = self;
    zone = zoneId;
    pos = at;
    positionKnown = true;
    revision = nextRevision;
}

bool WorldState::Apply(Packet& packet, WorldReply& reply, std::string* error)
{
    WorldState next = *this;
    Reader r(packet);
    const auto& raw = packet;
    // Başka aktör öldü (WIZ_DEAD, öldüren vuruş, HP 0): kaydı ölü işaretlenir; seçili hedefse hedef bırakılır,
    // HP sorgusu durur ve asistan sıradaki hedefi seçer (eski actorDied)
    auto actorKilled = [&](uint32 id) {
        if (!id || id == next.selfId)
            return;
        auto npc = next.npcs.find(id);
        if (npc != next.npcs.end())
        {
            const bool wasAlive = !npc->second.dead;
            npc->second.dead = true;
            if (wasAlive && npc->second.boss)
            {
                next.bossKills.push_back({++next.bossKillSeq, npc->second.id, npc->second.ssid, npc->second.name, next.zone, npc->second.pos});
                if (next.bossKills.size() > 16)
                    next.bossKills.erase(next.bossKills.begin());
            }
        }
        if (auto user = next.users.find(id); user != next.users.end())
            user->second.dead = true;
        reply.actorDied = id;
        if (next.target.id >= 0 && uint32(next.target.id) == id)
        {
            reply.targetDied = true;
            if (npc != next.npcs.end())
                next.target = {}; // ölü NPC bırakılır; ölü oyuncu hedefte kalır (diriltme skill'leri)
            else
                next.target.hp = 0, next.target.hpKnown = true;
        }
    };
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_MYINFO:
            // Yalnızca kimlik ve konum; geri kalanını CharacterState okur
            next.selfId = next.isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>();
            r.string8();
            next.pos = ReadPosition(r);
            next.positionKnown = true;
            break;

        case WIZ_USER_INOUT:
        {
            const uint8 mode = r.get<uint8>();
            if (mode == 2)
            {
                if (next.isKo1298)
                    next.users.erase(r.get<uint16>());
                else
                {
                    r.get<uint8>();
                    next.users.erase(r.get<uint32>());
                }
            }
            else if (mode == 1 || mode == 3 || mode == 4)
            {
                UserActor u = next.isKo1298 ? ReadUser1298(r) : ReadUser(r, next.zone);
                if (u.id == next.selfId)
                    break;
                if (next.users.size() >= MaxActors && !next.users.contains(u.id))
                    throw std::runtime_error("Çevredeki oyuncu sınırı aşıldı");
                next.users[u.id] = std::move(u);
            }
            else
                return false;
            break;
        }

        case WIZ_REQ_USERIN:
        {
            const int16 count = ReadCount(r, 999, "oyuncu");
            for (int n = 0; n < count; ++n)
            {
                UserActor u = next.isKo1298 ? ReadUser1298(r) : ReadUser(r, next.zone);
                if (u.id != next.selfId)
                    next.users[u.id] = std::move(u);
            }
            if (next.users.size() > MaxActors)
                throw std::runtime_error("Çevredeki oyuncu sınırı aşıldı");
            RemoveKnown(next.pendingUsers, next.users);
            break;
        }

        case WIZ_NPC_INOUT:
        {
            const uint8 mode = r.get<uint8>();
            if (mode == 1)
            {
                NpcActor n = next.isKo1298 ? ReadNpc1298(r) : ReadNpc(r);
                if (next.npcs.size() >= MaxActors && !next.npcs.contains(n.id))
                    throw std::runtime_error("Çevredeki NPC sınırı aşıldı");
                const uint32 spawnedId = (n.IsMonster() && !n.dead) ? n.id : 0;
                next.npcs[n.id] = std::move(n);
                reply.npcSpawned = spawnedId;
            }
            else if (mode == 2)
                next.npcs.erase(next.isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>());
            else
                return false;
            break;
        }

        case WIZ_REQ_NPCIN:
        {
            const int16 count = ReadCount(r, 999, "NPC");
            for (int n = 0; n < count; ++n)
            {
                NpcActor npc = next.isKo1298 ? ReadNpc1298(r) : ReadNpc(r);
                next.npcs[npc.id] = std::move(npc);
            }
            if (next.npcs.size() > MaxActors)
                throw std::runtime_error("Çevredeki NPC sınırı aşıldı");
            RemoveKnown(next.pendingNpcs, next.npcs);
            break;
        }

        case WIZ_NPC_MOVE:
        {
            if (next.isKo1298)
            {
                const uint32 id = r.get<uint16>();
                const Position p = ReadPosition(r);
                const int16 speed = r.get<int16>();
                if (auto it = next.npcs.find(id); it != next.npcs.end())
                {
                    it->second.pos = p;
                    it->second.speed = speed / 10.f;
                }
                else
                    AddUnique(next.pendingNpcs, id);
                break;
            }
            const uint8 mode = r.get<uint8>();
            const uint32 id = r.get<uint32>();
            const Position p = ReadPosition(r);
            const int16 speed = r.get<int16>();
            if (auto it = next.npcs.find(id); it != next.npcs.end())
            {
                it->second.pos = p;
                it->second.speed = speed / (mode == 2 ? 1000.f : 10.f);
            }
            break;
        }

        case WIZ_MOVE:
        {
            const uint32 id = next.isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>();
            const Position p = ReadPosition(r);
            r.get<int16>(); // hız
            const uint8 flag = r.get<uint8>();
            if (id == next.selfId)
            {
                // Kendi yankımız tahmin hedefidir; yalnızca sunucu düzeltmesi (255) konumu değiştirir
                if (flag != 255)
                    return false;
                next.pos = p;
                reply.relocated = true;
            }
            else if (auto it = next.users.find(id); it != next.users.end())
                it->second.pos = p;
            break;
        }

        case WIZ_REGIONCHANGE:
        {
            if (next.isKo1298)
            {
                // 1298: mod baytı yok, doğrudan [sayı i16] x [id u16]
                // KRİTİK (ingame.gd:20431): count == 0 ise mevcut oyuncu listesine dokunma!
                const int16 count = ReadCount(r, 999, "bölge oyuncu");
                if (count <= 0)
                    break;
                next.regionUsers.clear();
                next.pendingUsers.clear();
                for (int n = 0; n < count; ++n)
                {
                    const uint32 id = r.get<uint16>();
                    if (id == next.selfId)
                        continue;
                    AddUnique(next.regionUsers, id);
                    if (!next.users.contains(id))
                        AddUnique(next.pendingUsers, id);
                }
                std::erase_if(next.users, [&](const auto& entry) {
                    return std::find(next.regionUsers.begin(), next.regionUsers.end(), entry.first) == next.regionUsers.end();
                });
                break;
            }
            // 0: liste başlar, 1: kimlik grubu, 2: biriken bölge dışındaki oyuncular silinir (0x841B50)
            const uint8 mode = r.get<uint8>();
            if (mode == 0)
            {
                next.regionUsers.clear();
                next.pendingUsers.clear();
            }
            else if (mode == 1)
            {
                const int16 count = ReadCount(r, 999, "bölge oyuncu");
                for (int n = 0; n < count; ++n)
                {
                    const uint32 id = r.get<uint32>();
                    if (id == next.selfId)
                        continue;
                    AddUnique(next.regionUsers, id);
                    if (!next.users.contains(id))
                        AddUnique(next.pendingUsers, id);
                }
                if (next.regionUsers.size() > MaxActors)
                    throw std::runtime_error("Bölge oyuncu sınırı aşıldı");
            }
            else if (mode == 2)
                std::erase_if(next.users, [&](const auto& entry) {
                    return std::find(next.regionUsers.begin(), next.regionUsers.end(), entry.first) == next.regionUsers.end();
                });
            else
                return false;
            break;
        }

        case WIZ_NPC_REGION:
        {
            // Bölgedeki NPC'lerin tam listesi (0x83DAE0): kaydı olmayanlar istenir, listede olmayanlar silinir
            const int16 count = ReadCount(r, 999, "bölge NPC");
            // 1298/1299: count == 0 geldiğinde mevcut NPC listesi silinmez (KnightOnline-Godot _recv_region_list)
            if (next.isKo1298 && count == 0)
                return false;
            std::vector<uint32> region;
            region.reserve(count);
            for (int n = 0; n < count; ++n)
                region.push_back(next.isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>());
            next.pendingNpcs.clear();
            for (uint32 id : region)
                if (!next.npcs.contains(id))
                    next.pendingNpcs.push_back(id);
            std::erase_if(next.npcs, [&](const auto& entry) {
                return std::find(region.begin(), region.end(), entry.first) == region.end();
            });
            break;
        }

        case WIZ_WARP:
        {
            if (next.isKo1298 && raw.size() == 4)
            {
                next.pos.x = r.get<uint16>() / 10.f;
                next.pos.z = r.get<uint16>() / 10.f;
                next.positionKnown = true;
                reply.relocated = true;
                reply.heightPending = true;
                break;
            }
            if (raw.size() != 6)
                throw std::runtime_error("Geçersiz ışınlanma paketi uzunluğu");
            next.pos.x = r.get<uint16>() / 10.f;
            next.pos.z = r.get<uint16>() / 10.f;
            const uint16 height = r.get<uint16>();
            if (height != 0xFFFF) // FFFF: yükseklik istemcide sahneden bulunur
                next.pos.y = height / 10.f;
            next.positionKnown = true;
            reply.relocated = true;
            reply.heightPending = height == 0xFFFF;
            break;
        }

        case WIZ_ZONE_CHANGE:
        {
            const uint8 sub = r.get<uint8>();
            if (sub == 2)
            {
                // Bölge yüklendi: istemci 27/2 ile onaylar
                if (!r.empty())
                    throw std::runtime_error("Doğrulanmamış bölge yükleme alanı");
                Packet ack(WIZ_ZONE_CHANGE);
                ack << uint8(2);
                reply.packets.push_back(std::move(ack));
                break;
            }
            if (sub != 3)
                return false;
            if (next.isKo1298)
            {
                const uint8 zoneId = r.get<uint8>();
                r.get<uint8>(); // pad
                const Position at = ReadPosition(r);
                if (!r.empty())
                    r.get<uint8>(); // victory_nation
                if (zoneId == 0)
                    throw std::runtime_error("Geçersiz bölge kimliği");
                const uint32 self = next.selfId;
                auto keptBuffs = std::move(next.buffs);
                next.Reset(self, static_cast<uint16>(zoneId), at);
                next.buffs = std::move(keptBuffs);
                reply.zoneChanged = true;
                Packet ack(WIZ_ZONE_CHANGE);
                ack << uint8(1);
                reply.packets.push_back(std::move(ack));
                break;
            }
            if (raw.size() != 14)
                throw std::runtime_error("Geçersiz bölge geçişi paketi uzunluğu");
            const int16 zoneId = r.get<int16>();
            const int16 instance = r.get<int16>();
            const Position at = ReadPosition(r);
            r.skip(1 + 2); // yükleme ekranı, 2 bayt
            if (zoneId <= 0)
                throw std::runtime_error("Geçersiz bölge kimliği");
            const uint32 self = next.selfId;
            auto keptBuffs = std::move(next.buffs); // buff'lar bölge değişiminde sürer
            next.Reset(self, static_cast<uint16>(zoneId), at);
            next.zoneInstance = instance;
            next.buffs = std::move(keptBuffs);
            reply.zoneChanged = true;
            Packet ack(WIZ_ZONE_CHANGE);
            ack << uint8(1);
            reply.packets.push_back(std::move(ack));
            break;
        }

        case WIZ_DEAD:
        {
            if (next.isKo1298)
            {
                const uint32 deadId = r.get<uint16>();
                if (deadId != next.selfId)
                {
                    actorKilled(deadId);
                    break;
                }
                next.dead = true;
                next.buffs.clear();
                next.transformSkill = 0;
                next.transformUntil = 0;
                reply.died = true;
                break;
            }
            const uint32 deadId = r.get<uint32>();
            if (deadId != next.selfId)
            {
                // Başka aktör: isteğe bağlı alanlar olabilir; hedefse hedef bırakılır
                actorKilled(deadId);
                break;
            }
            next.killerId = r.get<uint32>();
            r.get<uint64>(); // kaybedilen tecrübe
            if (!r.empty())
                throw std::runtime_error("Doğrulanmamış ölüm paketi alanı");
            next.dead = true;
            // Ölünce tüm buff'lar ve dönüşüm düşer (istemci de simgeleri kaldırır); diriltmede yeniden atılır
            next.buffs.clear();
            next.transformSkill = 0;
            next.transformUntil = 0;
            reply.died = true;
            break;
        }

        case WIZ_REGENE:
        {
            if (next.isKo1298)
            {
                next.pos = ReadPosition(r);
                next.dead = false;
                next.killerId = 0;
                next.buffs.clear();
                next.transformSkill = 0;
                next.transformUntil = 0;
                reply.respawned = true;
                reply.relocated = true;
                break;
            }
            // x, z ve 3 bayt; y gelmez (istemci sahneden bulur)
            next.pos.x = r.get<uint16>() / 10.f;
            next.pos.z = r.get<uint16>() / 10.f;
            r.skip(3);
            if (raw.size() != 7 && raw.size() != 10)
                throw std::runtime_error("Doğrulanmamış yeniden doğma paketi");
            next.dead = false;
            next.killerId = 0;
            // Yeniden doğuşta önceki hayattan kalan buff kaydı olmamalı (ölüm paketi kaçmış olabilir)
            next.buffs.clear();
            next.transformSkill = 0;
            next.transformUntil = 0;
            reply.respawned = true;
            reply.relocated = true;
            reply.heightPending = true;
            break;
        }

        case WIZ_TARGET_HP:
        {
            const int32 id = next.isKo1298 ? int32(r.get<int16>()) : r.get<int32>();
            r.get<uint8>(); // tür
            const int32 maxHp = r.get<int32>();
            const int32 hp = r.get<int32>();
            if (next.isKo1298)
                r.skip(2); // hasar i16
            else
                r.skip(4 + 4); // hasar, ek
            if (id != next.target.id || id <= 0)
                return false;
            if (hp <= 0 && maxHp > 0)
            {
                // Hedefin HP'si 0: öldü (eski: HP 0 yanıtı actorDied sayılır)
                actorKilled(uint32(id));
                break;
            }
            // Ölü bilinen aktör için gecikmiş HP yanıtı yok sayılır (yeniden doğuşta NPC_INOUT kaydı yeniler)
            if (auto npc = next.npcs.find(uint32(id)); npc != next.npcs.end() && npc->second.dead)
                return false;
            next.target.maxHp = maxHp;
            next.target.hp = hp;
            next.target.hpKnown = true;
            next.target.updatedAt = SteadyMs();
            break;
        }

        case WIZ_STATE_CHANGE:
        {
            // [aktör i32/i16][tür u8][değer u32]: 1 duruş (1 ayakta, 2 oturuyor, 3 ölü), 3 blink (4 açık, 1/7 kapalı), 7 görünmezlik
            const int32 actor = next.isKo1298 ? int32(r.get<int16>()) : r.get<int32>();
            const uint8 type = r.get<uint8>();
            const uint32 value = r.get<uint32>();
            if (uint32(actor) == next.selfId)
            {
                // Kendi karakteri: blink / görünmezlik; duruş PlayerCharacter'da (m_combat.sitting) tutulur
                if (type == 3)
                    next.blinking = value == 4;
                else if (type == 7)
                    next.invisible = value != 0;
                else if (type == 14)
                    next.coverTitle = int32(value & 0xFFFF);
                else
                    return false;
                break;
            }
            auto user = next.users.find(uint32(actor));
            if (user == next.users.end())
                return false;
            if (type == 1)
            {
                user->second.sitting = value == 2;
                user->second.dead = value == 3;
            }
            else if (type == 3)
                user->second.blinking = value == 4;
            else if (type == 7)
                user->second.invisible = value != 0;
            else if (type == 14)
                user->second.coverTitle = uint16(value);
            else
                return false;
            break;
        }

        case WIZ_MAGIC_PROCESS:
        {
            MagicEvent e;
            e.phase = r.get<uint8>();
            if (e.phase == 5)
            {
                e.buffType = r.get<uint8>();
                next.buffs.erase(e.buffType);
            }
            else if (e.phase >= 1 && e.phase <= 4)
            {
                e.skillId = r.get<uint32>();
                e.caster = next.isKo1298 ? int32(r.get<int16>()) : r.get<int32>();
                e.target = next.isKo1298 ? int32(r.get<int16>()) : r.get<int32>();
                int32 data[6] = {};
                for (auto& v : data)
                    v = next.isKo1298 ? (r.remaining() >= 2 ? int32(r.get<int16>()) : 0) : r.get<int32>();
                e.data1 = data[1];
                e.data3 = data[3];
                e.data4 = data[4];
                e.failReason = e.phase == 4 ? data[3] : 0;
                // Dönüşüm (6. tür, eski ManagerApp NativeTransformation): veri[1] 1 başarılı, veri[3] kalan saniye
                if (e.phase == 3 && e.target >= 0 && uint32(e.target) == next.selfId && uint32(e.caster) == next.selfId)
                    if (const SkillRow* skill = GameData::Get(next.isKo1298).FindSkill(e.skillId); skill && skill->HasType(6) && data[1] == 1)
                    {
                        next.transformSkill = e.skillId;
                        next.transformUntil = data[3] > 0 ? SteadyMs() + data[3] * 1000ll : 0;
                    }
                // Kendine gelen buff (4. tür): buffType yuvası dolar
                if (e.phase == 3 && e.target >= 0 && uint32(e.target) == next.selfId)
                    if (const SkillRow* skill = GameData::Get(next.isKo1298).FindSkill(e.skillId); skill && skill->HasType(4) && skill->buffType > 0)
                    {
                        const int64_t now = SteadyMs();
                        int moveSpeed = 100;
                        if (skill->buffType == 6 || skill->buffType == 40)
                        {
                            if (data[4] > 0 && data[4] <= 300)
                                moveSpeed = data[4];
                            else if (skill->buffMoveSpeed > 0)
                                moveSpeed = skill->buffMoveSpeed;
                        }
                        const int durSec = (data[3] > 0 && data[3] <= 7200) ? data[3] : skill->buffDuration;
                        next.buffs[uint8(skill->buffType)] = {e.skillId, now, durSec > 0 ? now + durSec * 1000ll : 0, moveSpeed};
                    }
            }
            else if (e.phase == 7)
            {
                // Sunucu dönüşümü kaldırdı (gövdesiz)
                if (!next.transformSkill)
                    return false;
                next.transformSkill = 0;
                next.transformUntil = 0;
                break;
            }
            else
                return false; // 6: evcil skill / 1298 item buff / scroll wait
            reply.magic = e;
            break;
        }

        case WIZ_ATTACK:
        {
            if (next.isKo1298)
            {
                if (raw.size() != 6)
                    throw std::runtime_error("Geçersiz saldırı yanıtı uzunluğu");
                r.get<uint8>(); // tür
                AttackEvent e;
                e.result = r.get<uint8>();
                e.attacker = r.get<uint16>();
                e.target = r.get<uint16>();
                reply.attack = e;
                if (e.result == 2)
                    actorKilled(e.target);
                break;
            }
            if (raw.size() != 10 && raw.size() != 11)
                throw std::runtime_error("Geçersiz saldırı yanıtı uzunluğu");
            r.get<uint8>(); // tür
            AttackEvent e;
            e.result = r.get<uint8>();
            e.attacker = r.get<uint32>();
            e.target = r.get<uint32>();
            reply.attack = e;
            if (e.result == 2)
                actorKilled(e.target); // öldüren vuruş (WIZ_DEAD de gelir; işlem tekrarlansa da zararsız)
            break;
        }

        default:
            return false;
        }
    }
    catch (const std::exception& ex)
    {
        if (error)
            *error = ex.what();
        return false;
    }
    next.revision = revision + 1;
    *this = std::move(next);
    return true;
}

void WorldState::TakeRegionRequests(std::vector<Packet>& out)
{
    auto take = [&](std::vector<uint32>& ids, uint8 opcode, size_t batch) {
        for (size_t start = 0; start < ids.size(); start += batch)
        {
            const size_t count = std::min(batch, ids.size() - start);
            Packet packet(opcode);
            packet << int16(count);
            for (size_t n = 0; n < count; ++n)
            {
                if (isKo1298)
                    packet << uint16(ids[start + n]);
                else
                    packet << ids[start + n];
            }
            out.push_back(std::move(packet));
        }
        ids.clear();
    };
    take(pendingUsers, WIZ_REQ_USERIN, 200);
    take(pendingNpcs, WIZ_REQ_NPCIN, 999);
}

nlohmann::json WorldState::SummaryJson() const
{
    size_t monsters = 0;
    auto liveBosses = nlohmann::json::array();
    for (const auto& [id, npc] : npcs)
    {
        monsters += npc.IsMonster();
        if (npc.boss && !npc.dead)
            liveBosses.push_back({{"id", id}, {"ssid", npc.ssid}, {"name", npc.name}, {"x", std::round(npc.pos.x * 10) / 10}, {"z", std::round(npc.pos.z * 10) / 10}});
    }
    auto killList = nlohmann::json::array();
    for (const auto& bk : bossKills)
        killList.push_back({{"seq", bk.seq}, {"id", bk.id}, {"ssid", bk.ssid}, {"name", bk.name}, {"zone", bk.zone},
            {"zoneName", ZoneLabel(bk.zone)}, {"x", std::round(bk.pos.x * 10) / 10}, {"z", std::round(bk.pos.z * 10) / 10}});

    nlohmann::json targetJson = nullptr;
    if (target.id >= 0)
    {
        std::string name;
        if (auto it = npcs.find(uint32(target.id)); it != npcs.end())
            name = it->second.name;
        else if (auto user = users.find(uint32(target.id)); user != users.end())
            name = user->second.name;
        targetJson = {{"id", target.id}, {"name", name}, {"hpKnown", target.hpKnown}, {"hp", target.hp}, {"maxHp", target.maxHp}};
    }
    const int64_t now = SteadyMs();
    auto buffList = nlohmann::json::array();
    for (const auto& [type, buff] : buffs)
    {
        const SkillRow* skill = GameData::Get(isKo1298).FindSkill(buff.skillId);
        buffList.push_back({{"buffType", type}, {"skillId", buff.skillId}, {"name", skill ? skill->name : ""},
            {"remaining", buff.expiresAt ? std::max<int64_t>(0, (buff.expiresAt - now) / 1000) : -1}});
    }
    return {
        {"zone", zone},
        {"zoneAbility", zoneAbility},
        {"selfId", selfId},
        {"buffs", std::move(buffList)},
        {"zoneName", ZoneLabel(zone)},
        {"position", positionKnown ? PositionJson(pos) : nlohmann::json(nullptr)},
        {"dead", dead},
        {"blinking", blinking},
        {"invisible", invisible},
        {"transform", transformSkill ? nlohmann::json{{"skillId", transformSkill},
            {"name", GameData::Get(isKo1298).FindSkill(transformSkill) ? GameData::Get(isKo1298).FindSkill(transformSkill)->name : ""},
            {"remaining", transformUntil ? std::max<int64_t>(0, (transformUntil - now) / 1000) : -1}} : nlohmann::json(nullptr)},
        {"target", std::move(targetJson)},
        {"users", users.size()},
        {"npcs", npcs.size() - monsters},
        {"monsters", monsters},
        {"bosses", std::move(liveBosses)},
        {"bossKills", std::move(killList)},
        {"revision", revision},
    };
}

nlohmann::json WorldState::DetailJson() const
{
    auto j = SummaryJson();
    auto npcList = nlohmann::json::array();
    for (const auto& [id, n] : npcs)
        npcList.push_back({{"id", id}, {"ssid", n.ssid}, {"name", n.name}, {"monster", n.IsMonster()}, {"boss", n.boss}, {"special", n.IsSpecial()}, {"dead", n.dead}, {"type", n.type},
            {"sellingGroup", n.sellingGroup},
            {"nation", n.nation}, {"level", n.level}, {"position", PositionJson(n.pos)}});
    auto userList = nlohmann::json::array();
    for (const auto& [id, u] : users)
    {
        auto items = [](const auto& list) {
            auto out = nlohmann::json::array();
            for (size_t i = 0; i < list.size(); ++i)
                if (list[i].id)
                    out.push_back({{"slot", i}, {"id", list[i].id}, {"durability", list[i].durability}, {"flag", list[i].flag}});
            return out;
        };
        userList.push_back({{"id", id}, {"name", u.name}, {"clan", u.clan}, {"clanId", u.clanId}, {"clanGrade", u.clanGrade},
            {"clanMarkVersion", u.clanMarkVersion}, {"fame", u.fame}, {"clanLeader", u.fame == 1},
            {"nationalRank", u.nationalRank}, {"nationalRankType", u.nationalRankType}, {"nation", u.nation}, {"level", u.level},
            {"race", u.race}, {"classId", u.classId}, {"position", PositionJson(u.pos)}, {"dead", u.dead}, {"sitting", u.sitting},
            {"blinking", u.blinking}, {"invisible", u.invisible}, {"coverTitle", u.coverTitle}, {"transformModel", u.transformModel},
            {"equipment", items(u.equipment)}, {"cosmetics", items(u.cosmetics)}});
    }
    j["npcList"] = std::move(npcList);
    j["userList"] = std::move(userList);
    return j;
}

Packet MakeTargetSelectPacket(int32 targetId, bool force, bool isKo1298)
{
    // WIZ_TARGET_HP [hedef u32/i16][1: seçim, 0: HP yoklaması]
    Packet packet(WIZ_TARGET_HP);
    if (isKo1298)
        packet << int16(targetId) << uint8(force ? 1 : 0);
    else
        packet << uint32(targetId) << uint8(force ? 1 : 0);
    return packet;
}

Packet MakeRespawnPacket()
{
    Packet packet(WIZ_REGENE);
    packet << uint8(1); // kasabada doğ
    return packet;
}

Packet MakeTownPacket()
{
    Packet packet(WIZ_HOME);
    packet << uint8(0);
    return packet;
}
