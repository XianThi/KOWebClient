#include "Game/Loot.h"
#include "Game/ItemCatalog.h"
#include "Data/GameData.h"
#include "Game/PacketReader.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

LootSettings LootSettings::FromJson(const nlohmann::json& rules, const nlohmann::json& options)
{
    LootSettings s;
    if (options.is_object())
    {
        s.options = options;
        s.enabled = options.value("enabled", s.enabled);
        s.coins = options.value("coins", s.coins);
        s.pickupAll = options.value("pickupAll", s.pickupAll);
        s.radius = std::clamp(options.value("radius", s.radius), 3.f, 100.f);
        s.stackable = options.value("stackable", s.stackable);
        s.unique = options.value("unique", s.unique);
        s.minUpgrade = std::clamp(options.value("minUpgrade", 0), 0, 10);
        s.minPrice = std::max<int64_t>(0, options.value("minPrice", int64_t(0)));
        s.farmAreaOnly = options.value("farmAreaOnly", s.farmAreaOnly);
        s.partySync = options.value("partySync", s.partySync);
        s.reLoot = options.value("reLoot", s.reLoot);
        s.reLootThreshold = std::clamp(options.value("reLootThreshold", s.reLootThreshold), 1, 1000);
        for (const auto& f : options.value("filters", nlohmann::json::array()))
        {
            LootFilter filter;
            filter.name = f.value("name", std::string());
            filter.enabled = f.value("enabled", true);
            for (const auto& id : f.value("itemIds", nlohmann::json::array()))
                if (id.is_number_unsigned() && id.get<uint32>())
                    filter.itemIds.push_back(id.get<uint32>());
            filter.minUpgrade = std::clamp(f.value("minUpgrade", 0), 0, 10);
            for (const auto& v : f.value("rarities", nlohmann::json::array()))
                filter.rarities.push_back(v.get<int>());
            for (const auto& v : f.value("kinds", nlohmann::json::array()))
                filter.kinds.push_back(v.get<int>());
            filter.minPrice = std::max<int64_t>(0, f.value("minPrice", int64_t(0)));
            filter.nameContains = f.value("nameContains", std::string());
            std::transform(filter.nameContains.begin(), filter.nameContains.end(), filter.nameContains.begin(),
                [](unsigned char c) { return char(std::tolower(c)); });
            filter.pickup = f.value("pickup", true);
            filter.disposition = f.value("disposition", std::string("keep"));
            static const char* allowedDisposition[] = {"keep", "sell", "protect", "warehouse", "delete"};
            if (std::none_of(std::begin(allowedDisposition), std::end(allowedDisposition), [&](const char* a) { return filter.disposition == a; }))
                throw std::runtime_error("Geçersiz filtre işlemi: " + filter.disposition);
            s.filters.push_back(std::move(filter));
        }
        if (s.filters.size() > 64)
            throw std::runtime_error("En fazla 64 loot filtresi");
    }
    if (!rules.is_array())
        throw std::runtime_error("rules liste olmalı");
    for (const auto& r : rules)
    {
        ItemRule rule;
        rule.itemId = r.value("itemId", 0u);
        rule.pickup = r.value("pickup", false);
        rule.disposition = r.value("disposition", std::string("keep"));
        static const char* allowed[] = {"keep", "sell", "protect", "warehouse", "delete"};
        if (!rule.itemId || std::none_of(std::begin(allowed), std::end(allowed), [&](const char* a) { return rule.disposition == a; }))
            throw std::runtime_error("Geçersiz eşya kuralı: " + r.dump());
        s.rules[rule.itemId] = rule;
    }
    return s;
}

const ItemRule* LootSettings::Find(uint32 itemId) const
{
    // Kural tam kimlikle, yoksa temel eşya kimliğiyle (artı/uzantı farkı) eşleşir
    if (auto it = rules.find(itemId); it != rules.end())
        return &it->second;
    if (auto it = rules.find(itemId / 1000 * 1000); it != rules.end())
        return &it->second;
    return nullptr;
}

bool LootFilter::Matches(uint32 itemId, bool isKo1298) const
{
    if (!enabled)
        return false;
    if (!itemIds.empty() && std::find(itemIds.begin(), itemIds.end(), itemId) == itemIds.end()
        && std::find(itemIds.begin(), itemIds.end(), itemId / 1000 * 1000) == itemIds.end())
        return false;
    const bool needsMeta = minUpgrade > 0 || !rarities.empty() || !kinds.empty() || minPrice > 0 || !nameContains.empty();
    if (!needsMeta)
        return true;
    const ItemMeta meta = LookupItem(itemId, isKo1298);
    if (!meta.known)
        return false;
    if (meta.upgrade < minUpgrade)
        return false;
    if (!rarities.empty() && std::find(rarities.begin(), rarities.end(), meta.rarity) == rarities.end())
        return false;
    if (!kinds.empty() && std::find(kinds.begin(), kinds.end(), meta.kind) == kinds.end())
        return false;
    if (meta.sellPrice < minPrice)
        return false;
    if (!nameContains.empty())
    {
        std::string lower = meta.name;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (lower.find(nameContains) == std::string::npos)
            return false;
    }
    return true;
}

const LootFilter* LootSettings::MatchFilter(uint32 itemId, bool isKo1298) const
{
    for (const auto& f : filters)
        if (f.Matches(itemId, isKo1298))
            return &f;
    return nullptr;
}

bool LootSettings::WantsPickup(uint32 itemId, bool isKo1298) const
{
    if (itemId == kCoinItem)
        return coins;
    if (const ItemRule* rule = Find(itemId))
        return rule->pickup;
    const bool general = stackable || unique || minUpgrade > 0 || minPrice > 0;
    const ItemMeta meta = general ? LookupItem(itemId, isKo1298) : ItemMeta{};
    if (stackable && meta.known && meta.stackable)
        return true;
    // Fiyat sınırı: bilinmeyen ya da ucuz eşya (sayılabilir değilse) toplanmaz
    if (minPrice > 0 && (!meta.known || meta.sellPrice < minPrice))
        return false;
    if (unique && meta.known && (meta.rarity == 4 || meta.rarity == 12))
        return true;
    if (minUpgrade > 0 && meta.known && meta.upgrade >= minUpgrade)
        return true;
    if (const LootFilter* filter = MatchFilter(itemId, isKo1298))
        return filter->pickup;
    return pickupAll;
}

std::string LootSettings::Disposition(uint32 itemId, bool isKo1298) const
{
    if (const ItemRule* rule = Find(itemId))
        return rule->disposition;
    if (const LootFilter* filter = MatchFilter(itemId, isKo1298))
        return filter->disposition;
    return "keep";
}

void LootTracker::Expire(int64_t now)
{
    std::erase_if(m_bundles, [&](const auto& e) { return now - e.second.seenAt > kLifetimeMs; });
}

bool LootTracker::RemoveItem(uint32 bundleId, uint32 itemId)
{
    auto it = m_bundles.find(bundleId);
    if (it == m_bundles.end())
        return true;
    auto& b = it->second;
    if (itemId != 0)
    {
        for (auto& item : b.items)
            if (item.id == itemId)
            {
                item = {};
                break;
            }
    }
    if (b.slotsLeft > 0)
        --b.slotsLeft;
    return b.slotsLeft == 0;
}

void LootTracker::Failed(uint32 bundleId, int64_t now, int64_t retryDelayMs)
{
    if (auto it = m_bundles.find(bundleId); it != m_bundles.end())
    {
        ++it->second.attempts;
        it->second.retryAt = now + retryDelayMs * it->second.attempts;
    }
}

bool LootTracker::Apply(Packet& packet, const WorldState& world, CharacterState& self, int64_t now, LootEvent& event, std::string* error)
{
    PacketReader r(packet);
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_ITEM_DROP:
        {
            LootBundle b;
            b.actorId = world.isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>();
            b.id = r.get<uint32>();
            b.slotsLeft = world.isKo1298 ? uint8(6) : r.get<uint8>();
            if (!b.id)
                throw std::runtime_error("Kutu kimliği 0");
            // Konum ölen aktörden alınır. Aktör kaydı silinmişse (çıkış paketi önce geldi) kutu karakterin
            // konumunda varsayılır: kutu yalnız öldüren / partiye gelir, yani yakındadır; açılamazsa denemeler tükenir
            if (auto npc = world.npcs.find(b.actorId); npc != world.npcs.end())
                b.pos = npc->second.pos;
            else if (auto user = world.users.find(b.actorId); user != world.users.end())
                b.pos = user->second.pos;
            else
                return true; // Aktör konumu bilinmiyorsa world.pos uydurulmaz (uzaktan 0x24 / OPEN_TOO_FAR ban koruması)
            b.seenAt = now;
            if (m_bundles.size() >= 256)
                m_bundles.erase(m_bundles.begin());
            m_bundles[b.id] = b;
            event = {LootEvent::Kind::Dropped, b.id, 0};
            return true;
        }
        case WIZ_BUNDLE_OPEN_REQ:
        {
            if (world.isKo1298)
            {
                // 1298 (KnightOnline-Godot ingame.gd:20115): 6 x [eşya u32][adet i16], ardından [kutu u32][durum u8 (0: açıldı)]
                std::array<LootBundle::Item, 12> items{};
                uint8 nonEmpty = 0;
                for (size_t i = 0; i < 6; ++i)
                {
                    items[i].id = r.get<uint32>();
                    const int16 amt = r.get<int16>();
                    items[i].count = amt > 0 ? uint16(amt) : 0;
                    if (items[i].id)
                        ++nonEmpty;
                }
                const uint32 id = r.get<uint32>();
                const uint8 status = r.get<uint8>();
                if (status != 0)
                {
                    event = {LootEvent::Kind::OpenFailed, id, 0, status};
                    return true;
                }
                if (auto it = m_bundles.find(id); it != m_bundles.end())
                {
                    it->second.opened = true;
                    it->second.items = items;
                    it->second.slotsLeft = nonEmpty;
                    it->second.attempts = 0;
                }
                event = {LootEvent::Kind::Opened, id, 0};
                return true;
            }
            const uint32 id = r.get<uint32>();
            const uint8 status = r.get<uint8>();
            auto it = m_bundles.find(id);
            if (status != 1)
            {
                event = {LootEvent::Kind::OpenFailed, id, 0};
                return true;
            }
            std::array<LootBundle::Item, 12> items{};
            for (auto& item : items)
            {
                item.id = r.get<uint32>();
                item.count = r.get<uint16>();
            }
            if (it != m_bundles.end())
            {
                it->second.opened = true;
                it->second.items = items;
                it->second.attempts = 0;
            }
            event = {LootEvent::Kind::Opened, id, 0};
            return true;
        }
        case WIZ_ITEM_GET:
        {
            const uint8 status = r.get<uint8>();
            if (world.isKo1298)
            {
                // 1298 (KnightOnline-Godot ingame.gd:20181): [durum u8] ... sonda [kutu u32]
                if (status == 1 || status == 2 || status == 5)
                {
                    const uint8 slot = r.get<uint8>();
                    const uint32 itemId = r.get<uint32>();
                    const uint16 count = status != 2 ? uint16(std::max<int16>(0, r.get<int16>())) : 0;
                    self.coins = r.get<uint32>();
                    const uint32 id = r.get<uint32>();
                    if (status != 2 && itemId != kCoinItem)
                    {
                        if (slot >= self.inventory.size())
                            throw std::runtime_error("Loot envanter yuvası aralık dışında");
                        auto& item = self.inventory[slot];
                        if (item.id != itemId)
                        {
                            item = ItemSlot{};
                            if (const ItemBasicRow* basic = GameData::Get(world.isKo1298).FindItemBasic(itemId))
                                item.durability = int16(std::clamp<int32_t>(basic->maxDurability, 0, 32767));
                        }
                        item.id = itemId;
                        item.count = int16(count);
                    }
                    if (auto it = m_bundles.find(id); it != m_bundles.end())
                    {
                        for (auto& item : it->second.items)
                            if (item.id == itemId)
                            {
                                item = {};
                                break;
                            }
                        if (it->second.slotsLeft)
                            --it->second.slotsLeft;
                    }
                    event = {LootEvent::Kind::Taken, id, itemId};
                    return true;
                }
                uint32 itemId = 0;
                if (status == 3 || status == 4)
                {
                    itemId = r.get<uint32>();
                    r.string16(); // taker
                }
                else if (status == 0 || status == 7)
                    itemId = r.get<uint32>();
                const uint32 id = r.remaining() >= 4 ? r.get<uint32>() : 0;
                event = {LootEvent::Kind::TakeFailed, id, itemId, status};
                return true;
            }
            if (status == 4)
            {
                event = {LootEvent::Kind::TakeFailed, 0, 0};
                return true;
            }
            const uint32 id = r.get<uint32>();
            if (status == 1 || status == 2 || status == 5)
            {
                const uint8 slot = r.get<uint8>();
                const uint32 itemId = r.get<uint32>();
                const uint16 count = status != 2 ? r.get<uint16>() : 0;
                self.coins = r.get<uint32>();
                if (status != 2 && itemId != kCoinItem)
                {
                    if (slot >= self.inventory.size())
                        throw std::runtime_error("Loot envanter yuvası aralık dışında");
                    auto& item = self.inventory[slot];
                    if (item.id != itemId)
                    {
                        // Yeni yuva: yanıtta dayanıklılık yok, istemci gibi eşyanın tam dayanıklılığı yazılır (eski updateLootInventory)
                        item = ItemSlot{};
                        if (const ItemBasicRow* basic = GameData::Get(world.isKo1298).FindItemBasic(itemId))
                            item.durability = int16(std::clamp<int32_t>(basic->maxDurability, 0, 32767));
                    }
                    item.id = itemId;
                    item.count = int16(count); // yuvadaki yeni toplam
                }
                if (auto it = m_bundles.find(id); it != m_bundles.end())
                {
                    for (auto& item : it->second.items)
                        if (item.id == itemId)
                        {
                            item = {};
                            break;
                        }
                    if (it->second.slotsLeft)
                        --it->second.slotsLeft;
                }
                event = {LootEvent::Kind::Taken, id, itemId};
                return true;
            }
            // 0: başarısız (bu kutu yeniden denenmez), 3: parti üyesi aldı, diğerleri: kutu bu karakter için kapandı
            event = {LootEvent::Kind::TakeFailed, id, 0};
            return true;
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
}

Packet MakeBundleOpenPacket(uint32 bundleId)
{
    Packet p(WIZ_BUNDLE_OPEN_REQ);
    p << bundleId;
    return p;
}

Packet MakeLootTakePacket(uint32 bundleId, uint32 itemId, uint16 slot, bool isKo1298)
{
    Packet p(WIZ_ITEM_GET);
    if (isKo1298)
        p << bundleId << itemId;
    else
        p << bundleId << itemId << slot;
    return p;
}

Packet MakeItemRemovePacket(uint8 slot, uint32 itemId, bool isKo1298)
{
    Packet p(WIZ_ITEM_REMOVE);
    if (isKo1298)
        p << uint8(2) << slot << itemId;
    else
        p << uint8(2) << slot << itemId << uint8(0);
    return p;
}
