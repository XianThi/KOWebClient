#include "Game/Services.h"
#include "Data/GameData.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <stdexcept>

namespace
{
ServiceNpc ReadNpc(const nlohmann::json& j)
{
    ServiceNpc npc;
    if (!j.is_object())
        return npc;
    npc.mode = j.value("mode", std::string(j.contains("ssid") ? "ssid" : "nearest"));
    if (npc.mode != "nearest" && npc.mode != "fixed" && npc.mode != "ssid")
        throw std::runtime_error("NPC seçimi nearest, fixed veya ssid olmalı");
    npc.type = j.value("type", 0);
    npc.positionId = j.value("positionId", 0u);
    npc.ssid = j.value("ssid", uint16(0));
    npc.zone = j.value("zone", uint16(0));
    npc.pos = {j.value("x", 0.f), 1e30f, j.value("z", 0.f)};
    npc.name = j.value("name", std::string());
    return npc;
}
} // namespace

ServiceSettings ServiceSettings::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        throw std::runtime_error("Hizmet ayarları nesne olmalı");
    ServiceSettings s;
    s.enabled = j.value("enabled", false);
    const auto supply = j.value("supply", nlohmann::json::object());
    s.supply.enabled = supply.value("enabled", false);
    s.supply.npc = ReadNpc(supply.value("npc", nlohmann::json()));
    for (const auto& item : supply.value("items", nlohmann::json::array()))
    {
        SupplyItem it;
        it.itemId = item.value("itemId", 0u);
        it.page = item.value("page", uint8(0));
        it.shopSlot = item.value("slot", uint8(0));
        it.minCount = std::clamp(item.value("minCount", 0), 0, 32767);
        it.targetCount = std::clamp(item.value("targetCount", 0), 0, 32767);
        if (!it.itemId || it.targetCount <= it.minCount)
            throw std::runtime_error("İkmal ürünü geçersiz (eşya ve hedef > en az olmalı): " + item.dump());
        s.supply.items.push_back(it);
    }
    s.supply.repairOnVisit = supply.value("repairOnVisit", false);
    const auto repair = j.value("repair", nlohmann::json::object());
    s.repair.enabled = repair.value("enabled", false);
    s.repair.npc = ReadNpc(repair.value("npc", nlohmann::json()));
    s.repair.thresholdPercent = std::clamp(repair.value("thresholdPercent", 20), 0, 99);
    s.repair.supplyOnVisit = repair.value("supplyOnVisit", false);
    s.repair.includeInventory = repair.value("includeInventory", false);
    const auto sell = j.value("sell", nlohmann::json::object());
    s.sell.enabled = sell.value("enabled", false);
    s.sell.npc = ReadNpc(sell.value("npc", nlohmann::json()));
    s.sell.allExceptProtected = sell.value("allExceptProtected", false);
    const auto bank = j.value("bank", nlohmann::json::object());
    s.bank.enabled = bank.value("enabled", false);
    s.bank.npc = ReadNpc(bank.value("npc", nlohmann::json()));
    s.freeSlotsBelow = std::clamp(j.value("inventoryTrip", nlohmann::json::object()).value("freeSlotsBelow", 2), 1, 28);
    const auto travel = j.value("travel", nlohmann::json::object());
    s.townBefore = travel.value("townBefore", false);
    s.chatBeforeReturn = travel.value("chatBeforeReturn", false);
    s.chatText = travel.value("chatText", s.chatText);
    if (s.chatText.empty() || s.chatText.size() > 256 || s.chatText.find_first_of("\r\n") != std::string::npos)
        throw std::runtime_error("Dönüş mesajı 1-256 bayt, tek satır olmalı");
    if (s.enabled && ((s.supply.enabled && !s.supply.npc.Valid()) || (s.repair.enabled && !s.repair.npc.Valid())
            || (s.sell.enabled && !s.sell.npc.Valid()) || (s.bank.enabled && !s.bank.npc.Valid())))
        throw std::runtime_error("Açık hizmetlerin NPC'si seçilmeli");
    return s;
}

namespace
{
float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
} // namespace

int ClassifyServiceNpcType(const NpcActor& npc)
{
    if (npc.IsMonster() || npc.objectType != 0 || npc.name.empty())
        return 0;
    const std::string low = Lower(npc.name);
    // 1298 NPC_WAREHOUSE = 31, NPC_TINKER (tamirci/sundries) = 22
    if (npc.type == 31 || low.find("inn hostess") != std::string::npos || low.find("innkeeper") != std::string::npos)
        return 3; // Banka
    const uint32 sg = npc.sellingGroup >= 1000 ? (npc.sellingGroup / 1000) : npc.sellingGroup;
    if (sg == 253 || (npc.sellingGroup > 0 && (low.find("potion") != std::string::npos || low.find("portion") != std::string::npos || low.find("poton") != std::string::npos)))
        return 4; // Potçu (1298 sell_group 253)
    if (sg == 255 || npc.type == 22 || (npc.sellingGroup > 0 && low.find("sundries") != std::string::npos))
        return 1; // Misc / RPR / Sundries (1298 sell_group 255)
    return 0;
}

std::optional<ServiceTarget> ResolveServiceNpc(const ServiceNpc& npc, uint16 zone, const Position& here, bool isKo1298,
    const std::unordered_map<uint32, NpcActor>& liveNpcs, std::string& error)
{
    auto fromRow = [](const NpcPositionRow& row) {
        return ServiceTarget{uint16(row.zone), {row.x, row.y, row.z}, row.name, uint16(row.ssid)};
    };
    if (npc.mode == "fixed")
    {
        const auto row = GameData::FindNpcPositionById(npc.positionId, isKo1298);
        if (!row)
        {
            error = isKo1298 ? "Seçilen NPC kaydı 1298 tablosunda yok" : "Seçilen NPC kaydı Data.db'de yok";
            return std::nullopt;
        }
        return fromRow(*row);
    }
    if (npc.mode == "nearest")
    {
        std::optional<ServiceTarget> best;
        float nearest = 1e30f;
        const auto positions = GameData::NpcPositions(isKo1298);
        for (const auto& row : positions)
            if (row.zone == zone && row.type == npc.type)
                if (const float d = Flat({row.x, row.y, row.z}, here); d < nearest)
                {
                    nearest = d;
                    best = fromRow(row);
                }
        // Çevrede canlı olarak görünen uygun hizmet NPC'si varsa (özellikle henüz öğrenilmemiş 1298 haritalarında) doğrudan değerlendir
        for (const auto& [id, actor] : liveNpcs)
        {
            const int t = ClassifyServiceNpcType(actor);
            if (t == 0)
                continue;
            const bool match = (t == npc.type) || (npc.type == 2 && t == 1);
            if (!match)
                continue;
            if (const float d = Flat(actor.pos, here); d < nearest)
            {
                nearest = d;
                best = ServiceTarget{zone, actor.pos, actor.name, actor.ssid};
            }
        }
        if (!best)
        {
            const auto& types = GameData::Get(isKo1298).npcTypes;
            const auto it = types.find(npc.type);
            const std::string tName = it != types.end() ? it->second : std::to_string(npc.type);
            error = isKo1298
                ? std::format("Bu haritada kayıtlı 1298 '{}' NPC'si yok (kasabada yanından geçince otomatik öğrenilir veya Çevre -> NPC'den seçin)", tName)
                : std::format("Bu haritada '{}' türünde NPC kaydı yok (NpcPosition)", tName);
            return std::nullopt;
        }
        return best;
    }
    return ServiceTarget{npc.zone, npc.pos, npc.name, npc.ssid};
}

const NpcActor* MatchServiceNpc(const std::unordered_map<uint32, NpcActor>& npcs, const ServiceTarget& target)
{
    const std::string name = Lower(target.name);
    const NpcActor* best = nullptr;
    float nearest = 1e30f;
    for (const auto& [id, n] : npcs)
    {
        if (n.IsMonster())
            continue;
        const float d = Flat(n.pos, target.pos);
        // Prototip veya ad eşleşmesi kayıtlı konumun 15 m çevresinde; ikisi de yoksa 4 m içindeki NPC
        const bool same = (target.ssid && n.ssid == target.ssid) || (!name.empty() && Lower(n.name) == name);
        if ((same && d <= 15) || (!same && d <= 4))
            if (d < nearest)
            {
                nearest = d;
                best = &n;
            }
    }
    return best;
}

Packet MakeNpcOpenPacket(uint32 npcId, bool isKo1298)
{
    Packet p(WIZ_NPC_EVENT);
    if (isKo1298)
        p << int16(npcId); // 1298 (ingame.gd:9475): sadece [npcId i16]
    else
        p << uint8(1) << npcId << uint32(0xFFFFFFFF);
    return p;
}

Packet MakeShopBuyPacket(uint32 groupId, uint32 npcId, uint32 itemId, uint8 inventorySlot, uint16 count, uint8 page, uint8 shopSlot, bool isKo1298)
{
    Packet p(WIZ_ITEM_TRADE);
    if (isKo1298)
        p << uint8(1) << groupId << int16(npcId) << itemId << inventorySlot << int16(count);
    else
        p << uint8(1) << groupId << npcId << uint8(1) << itemId << inventorySlot << count << page << shopSlot;
    return p;
}

Packet MakeShopSellPacket(uint32 groupId, uint32 npcId, uint32 itemId, uint8 inventorySlot, uint16 count, bool isKo1298)
{
    Packet p(WIZ_ITEM_TRADE);
    if (isKo1298)
        p << uint8(2) << itemId << inventorySlot << int16(count);
    else
        p << uint8(2) << groupId << npcId << uint8(1) << itemId << inventorySlot << count << uint8(0);
    return p;
}

Packet MakeRepairPacket(uint8 storage, uint8 slot, uint32 npcId, uint32 itemId, bool isKo1298)
{
    Packet p(WIZ_ITEM_REPAIR);
    if (isKo1298)
        p << storage << slot << itemId;
    else
        p << storage << slot << npcId << itemId;
    return p;
}

Packet MakeWarehouseOpenPacket(uint32 npcId, bool isKo1298)
{
    Packet p(WIZ_WAREHOUSE);
    if (isKo1298)
        p << uint8(1);
    else
        p << uint8(1) << npcId;
    return p;
}

Packet MakeWarehouseDepositPacket(uint32 npcId, uint32 itemId, uint8 page, uint8 inventorySlot, uint8 bankSlot, uint32 count, bool isKo1298)
{
    Packet p(WIZ_WAREHOUSE);
    if (isKo1298)
        p << uint8(2) << itemId << page << inventorySlot << bankSlot << count;
    else
        p << uint8(2) << npcId << itemId << page << inventorySlot << bankSlot << count;
    return p;
}
