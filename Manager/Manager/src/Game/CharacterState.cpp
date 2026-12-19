#include "Game/CharacterState.h"
#include "Data/GameData.h"
#include "Game/CharacterCreation.h"
#include "Game/ItemCatalog.h"
#include "Game/PacketReader.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace
{
using Reader = PacketReader;

// Benzersiz eşya ayrıntısı: string16 ad, u8, u8, u16, u16, u8
void SkipUnique(Reader& r)
{
    r.string16();
    r.skip(1 + 1 + 2 + 2 + 1);
}

int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// rental: MYINFO eşyalarında kiralık dakika alanı vardır; banka/VIP depo eşyalarında yoktur
ItemSlot ReadItem(Reader& r, bool rental = true)
{
    ItemSlot i;
    i.id = r.get<uint32>();
    i.durability = r.get<int16>();
    i.count = r.get<int16>();
    i.flag = r.get<uint8>();
    if (rental)
        r.get<uint16>(); // kiralık dakika
    i.uniqueId = r.get<uint32>();
    if (i.uniqueId)
        SkipUnique(r);
    i.expiration = r.get<uint32>();
    return i;
}

// CGameProcMain MYINFO (ManagerApp myInfo): yalnızca tabloda kullanılan alanlar saklanır, diğerleri atlanır.
void ReadMyInfo(Reader& r, CharacterState& s)
{
    s.id = r.get<uint32>();
    s.name = r.string8();
    r.skip(2 + 2 + 2); // x, z, y
    s.nation = r.get<uint8>();
    s.race = r.get<uint8>();
    s.classId = r.get<int16>();
    r.skip(1 + 4 + 4); // yüz, saç, 4 x u8
    s.level = r.get<uint8>();
    s.freeStatPoints = r.get<int16>();
    s.maxExperience = r.get<uint64>();
    s.experience = r.get<uint64>();
    r.skip(4 + 4); // loyalty, aylık loyalty
    s.clanId = r.get<int16>();
    r.skip(1 + 2 + 1); // fame, allianceId, clanFlag
    s.clan = r.string8();
    r.skip(1 + 1); // clanGrade, clanRanking
    s.clanMarkVersion = r.get<int16>();
    r.skip(2 + 4 + 4 + 4); // capeId, capeColor, E40, E44
    s.maxHp = r.get<int16>();
    s.hp = r.get<int16>();
    s.maxMp = r.get<int16>();
    s.mp = r.get<int16>();
    s.maxWeight = r.get<uint32>();
    s.weight = r.get<uint32>();
    for (size_t n = 0; n < s.stats.size(); ++n)
    {
        s.stats[n] = r.get<uint8>();
        s.statBonus[n] = r.get<uint8>();
    }
    r.skip(2 + 2 + 6); // attack, defense, 6 direnç
    s.coins = r.get<uint32>();
    r.skip(1 + 2); // authority, 2 byte
    for (auto& v : s.skillPoints)
        v = r.get<uint8>();
    for (auto& v : s.equipment)
        v = ReadItem(r);
    for (auto& v : s.inventory)
        v = ReadItem(r);
    for (auto& v : s.costume)
        v = ReadItem(r);
    for (auto& v : s.magicBags)
        v = ReadItem(r);
    for (auto& v : s.magicBagItems)
        v = ReadItem(r);
    for (int n = 0; n < 4; ++n) // pet eşyaları
        ReadItem(r);
    r.get<uint8>(); // nativeE1C
    const uint8 premiumCount = r.get<uint8>();
    if (premiumCount > 6)
        throw std::runtime_error("MYINFO premium sayısı 6'yı aşıyor");
    int16 premiumValues[256] = {};
    bool premiumTypes[256] = {};
    for (unsigned n = 0; n < premiumCount; ++n)
    {
        const uint8 type = r.get<uint8>();
        premiumTypes[type] = true;
        premiumValues[type] = r.get<int16>();
    }
    const uint8 activePremium = r.get<uint8>();
    s.premium = activePremium != 0 && premiumTypes[activePremium] && premiumValues[activePremium] >= 0;
    r.skip(1 + 4 + 5); // DD86, E14, 5 özellik bayrağı
    r.skip(1 + 2);     // genie izni, puan
    r.skip(6 + 8);
    s.coverTitle = r.get<uint16>();   // eski ManagerApp CharacterGameplay: kapak unvanı
    s.abilityTitle = r.get<uint16>(); // yetenek unvanı
    r.skip(4 + 1 + 1 + 1 + 1 + 1);
    if (!r.empty())
        throw std::runtime_error("MYINFO sonunda doğrulanmamış alanlar var");
    s.loaded = true;
}

ItemSlot ReadItem1298(Reader& r)
{
    ItemSlot i;
    i.id = r.get<uint32>();
    i.durability = r.get<int16>();
    i.count = r.get<int16>();
    i.flag = r.get<uint8>();
    i.expiration = r.get<uint16>(); // 1298: kalan süre (i16/u16)
    return i;
}

// 1298 MYINFO (KnightOnline-Godot ingame.gd _recv_my_info):
// u16 id, string8 ad, 3 x u16/i16 konum, ulus/ırk/sınıf/yüz/saç/rütbe/unvan/seviye,
// u16 bonus puan, u32 maxExp/exp/loyalty/aylık, klan, HP/MP, 5 stat, atk/def, 6 direnç,
// u32 noah, yetki, NP sıralamaları, 9 skill puanı, 14 ekipman + 28 envanter (11B/yuva), premium.
void ReadMyInfo1298(Reader& r, CharacterState& s)
{
    s.id = r.get<uint16>();
    s.name = r.string8();
    r.skip(2 + 2 + 2); // x, z, y
    s.nation = r.get<uint8>();
    s.race = r.get<uint8>();
    s.classId = r.get<int16>();
    r.skip(1 + 1 + 1 + 1); // yüz, saç, rütbe, unvan
    s.level = r.get<uint8>();
    s.freeStatPoints = int16(r.get<uint16>());
    s.maxExperience = r.get<uint32>();
    s.experience = r.get<uint32>();
    r.skip(4 + 4 + 1); // loyalty, aylık loyalty, 1 bayt
    s.clanId = r.get<int16>();
    r.skip(1 + 2 + 1); // duty, alliance, 1 bayt
    s.clan = r.string8();
    r.skip(1 + 1); // clanGrade, clanRank
    s.clanMarkVersion = r.get<int16>();
    r.skip(2); // capeId
    s.maxHp = r.get<int16>();
    s.hp = r.get<int16>();
    s.maxMp = r.get<int16>();
    s.mp = r.get<int16>();
    s.maxWeight = 0;
    s.weight = 0;
    for (size_t n = 0; n < s.stats.size(); ++n)
    {
        s.stats[n] = r.get<uint8>();
        s.statBonus[n] = r.get<uint8>();
    }
    r.skip(2 + 2 + 6); // attack, defense, 6 direnç
    s.coins = r.get<uint32>();
    r.skip(1 + 1 + 1); // authority, npTotalRank, npMonthlyRank
    for (auto& v : s.skillPoints)
        v = r.get<uint8>();
    for (auto& v : s.equipment)
        v = ReadItem1298(r);
    for (auto& v : s.inventory)
        v = ReadItem1298(r);
    s.costume = {};
    s.magicBags = {};
    s.magicBagItems = {};
    s.premium = false;
    if (r.remaining() >= 4)
    {
        r.get<uint8>(); // premium alt bayt
        const uint8 premType = r.get<uint8>();
        const uint16 premHours = r.get<uint16>();
        s.premium = premType != 0 && premHours > 0;
    }
    if (r.remaining() >= 5)
        r.skip(1 + 4);
    s.coverTitle = 0;
    s.abilityTitle = 0;
    s.loaded = true;
}

std::string RaceName(uint8 race)
{
    for (const auto& choice : CharacterCreationMetadata()["choices"])
        if (choice.value("race", 0) == race)
            return choice.value("raceName", std::string());
    return race ? "Irk " + std::to_string(race) : "";
}

ItemInfo MakeItemInfo(const ItemSlot& slot, const ItemMeta& meta)
{
    ItemInfo item;
    item.id = slot.id;
    item.name = meta.known ? meta.name : "#" + std::to_string(slot.id);
    item.count = slot.count > 0 ? uint32_t(slot.count) : 1;
    if (meta.known && meta.maxDurability > 1 && !meta.stackable)
    {
        item.durabilityPercent = std::clamp(int(std::lround(100.0 * slot.durability / meta.maxDurability)), 0, 100);
        item.durabilityRaw = std::max<int>(0, slot.durability);
    }
    item.flag = slot.flag;
    item.expiration = slot.expiration;
    return item;
}
} // namespace

bool CharacterState::Apply(Packet& packet, std::string* error)
{
    CharacterState next = *this;
    Reader r(packet);
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_MYINFO:
            if (next.isKo1298)
                ReadMyInfo1298(r, next);
            else
                ReadMyInfo(r, next);
            break;
        case WIZ_HP_CHANGE:
            next.maxHp = r.get<int16>();
            next.hp = r.get<int16>();
            break;
        case WIZ_MSP_CHANGE:
            next.maxMp = r.get<int16>();
            next.mp = r.get<int16>();
            break;
        case WIZ_EXP_CHANGE:
            if (next.isKo1298)
            {
                next.experience = r.get<uint32>();
                break;
            }
            if (r.get<uint8>() == 2) // mode 2 başka bir değer taşır
                return false;
            next.experience = r.get<uint64>();
            break;
        case WIZ_LEVEL_CHANGE:
        {
            if (next.isKo1298)
            {
                const uint32 userId = r.get<uint16>();
                const uint8 newLevel = r.get<uint8>();
                if (userId != next.id || newLevel == next.level)
                    return false;
                next.level = newLevel;
                next.freeStatPoints = int16(r.get<uint16>());
                next.skillPoints[0] = r.get<uint8>();
                next.maxExperience = r.get<uint32>();
                next.experience = r.get<uint32>();
                if (r.remaining() >= 8)
                {
                    next.maxHp = r.get<int16>();
                    next.hp = r.get<int16>();
                    next.maxMp = r.get<int16>();
                    next.mp = r.get<int16>();
                }
                break;
            }
            const uint32 userId = r.get<uint32>();
            const uint8 newLevel = r.get<uint8>();
            if (userId != next.id || newLevel == next.level)
                return false;
            next.level = newLevel;
            next.freeStatPoints = r.get<int16>();
            next.skillPoints[0] = r.get<uint8>();
            next.maxExperience = r.get<uint64>();
            next.experience = r.get<uint64>();
            break;
        }
        case WIZ_WEIGHT_CHANGE:
            next.weight = r.get<uint32>();
            break;
        case WIZ_SKILL_POINT_CHANGE:
        {
            // [ağaç u8][değer u8]: 1298/1299'da sunucu reddedince eski değer döner ve serbest puan 1 iade edilir
            const uint8 tree = r.get<uint8>();
            const uint8 value = r.get<uint8>();
            if (tree >= next.skillPoints.size())
                return false;
            next.skillPoints[tree] = value;
            if (next.isKo1298)
                next.skillPoints[0] = uint8(std::min<int>(255, int(next.skillPoints[0]) + 1));
            break;
        }
        case WIZ_STAT_POINT_CHANGE:
        {
            const uint8 type = r.get<uint8>();
            const int16 value = r.get<int16>();
            if (type >= 1 && type <= next.stats.size())
                next.stats[type - 1] = uint8(std::clamp<int16>(value, 0, 255));
            next.maxHp = r.get<int16>();
            next.maxMp = r.get<int16>();
            r.get<int16>(); // attack
            if (!next.isKo1298)
                next.maxWeight = r.get<uint32>();
            break;
        }
        case WIZ_GOLD_CHANGE:
        {
            const uint8 type = r.get<uint8>();
            r.get<uint32>(); // miktar
            const uint32 total = r.get<uint32>();
            if (!next.isKo1298 && (type == 4 || type == 5)) // parti/çarpan bildirimleri cüzdanı değiştirmez
                return false;
            next.coins = total;
            break;
        }
        case WIZ_ITEM_COUNT_CHANGE:
        {
            const int16 count = r.get<int16>();
            if (count < 0 || count > 128)
                throw std::runtime_error("Geçersiz eşya güncelleme sayısı");
            for (int n = 0; n < count; ++n)
            {
                const uint8 area = r.get<uint8>(), slot = r.get<uint8>();
                ItemSlot value;
                value.id = r.get<uint32>();
                const uint32 amount = r.get<uint32>();
                if (amount > 32767)
                    throw std::runtime_error("Eşya adedi 32767'yi aşıyor");
                value.count = int16(amount);
                r.get<uint8>(); // bildirim
                value.durability = r.get<int16>();
                if (!next.isKo1298)
                {
                    value.uniqueId = r.get<uint32>();
                    if (value.uniqueId)
                        SkipUnique(r);
                    value.expiration = r.get<uint32>();
                }
                if (!value.count)
                    value = ItemSlot{};
                // RX bölge numaraları: 0 ekipman, 1 envanter; 2/7 yalnızca bildirim
                if (area == 0 && slot < next.equipment.size())
                    next.equipment[slot] = value;
                else if (area == 1 && slot < next.inventory.size())
                    next.inventory[slot] = value;
                else if (area != 2 && area != 7)
                    throw std::runtime_error("Doğrulanmamış eşya bölgesi " + std::to_string(area));
            }
            break;
        }
        case WIZ_WAREHOUSE:
            if (next.isKo1298)
            {
                // 1298 (KnightOnline-Godot ingame.gd:12854): [1][u8][noah u32][192 x (id u32, dur i16, count i16)]
                if (r.get<uint8>() != 1)
                    return false;
                r.get<uint8>();
                if (r.remaining() < 4 + next.bank.size() * 8)
                    return false;
                next.bankCoins = r.get<uint32>();
                for (auto& v : next.bank)
                {
                    v = ItemSlot{};
                    v.id = r.get<uint32>();
                    v.durability = r.get<int16>();
                    v.count = r.get<int16>();
                }
                next.bankKnown = true;
                next.bankCapturedAt = NowMs();
                break;
            }
            // Banka açılış yanıtı (ManagerApp warehouseReply): alt tür 1, durum 1 -> Noah + 192 eşya.
            // Diğer alt türler (yatırma/çekme onayları, Inn menüsü) ve başarısız açılış durumu değiştirmez.
            if (r.get<uint8>() != 1 || r.get<uint8>() != 1)
                return false;
            next.bankCoins = r.get<uint32>();
            for (auto& v : next.bank)
                v = ReadItem(r, false);
            if (!r.empty())
                throw std::runtime_error("Banka paketinin sonunda doğrulanmamış veri var");
            next.bankKnown = true;
            next.bankCapturedAt = NowMs();
            break;
        case WIZ_VIP_STORAGE:
            // VIP depo açılış yanıtı (ManagerApp ReadNativeInventoryPacket): alt tür 1, durum 1 ->
            // şifre bayrağı, 4 sayfa (açık mı, bitiş), 192 eşya. Diğer alt türler durumu değiştirmez.
            if (r.get<uint8>() != 1 || r.get<uint8>() != 1)
                return false;
            next.vipPasswordSet = r.get<uint8>() != 0;
            for (size_t n = 0; n < VipStoragePages; ++n)
            {
                next.vipPageUnlocked[n] = r.get<uint8>() != 0;
                next.vipPageExpiration[n] = r.get<uint32>();
            }
            for (auto& v : next.vipStorage)
                v = ReadItem(r, false);
            next.vipKnown = true;
            next.vipCapturedAt = NowMs();
            break;
        default:
            return false;
        }
    }
    catch (const std::exception& e)
    {
        if (error)
            *error = e.what();
        return false;
    }
    *this = std::move(next);
    return true;
}

void CharacterState::Fill(CharacterInfo& info) const
{
    if (!loaded)
        return;
    if (!name.empty())
        info.characterName = name;
    info.nation = GameData::Get().NationName(nation);
    info.race = RaceName(race);
    info.className = GameData::Get().ClassName(classId);
    info.level = level;
    info.expPercent = maxExperience ? std::floor(10000.0 * double(experience) / double(maxExperience)) / 100.0 : 0.0;
    info.hp = hp;
    info.maxHp = maxHp;
    info.mp = mp;
    info.maxMp = maxMp;
    info.weight = weight / 10.0;
    info.maxWeight = maxWeight / 10.0;
    info.gold = coins;

    info.equipment.clear();
    for (size_t n = 0; n < equipment.size(); ++n)
    {
        if (!equipment[n].id)
            continue;
        ItemInfo item = MakeItemInfo(equipment[n], LookupItem(equipment[n].id, isKo1298));
        item.slot = GameData::Get().EquipmentSlotName(static_cast<int>(n));
        item.index = static_cast<int>(n);
        info.equipment.push_back(std::move(item));
    }

    // Yuva numarasıyla (Web pencere ızgarasına yerleştirir); kozmetik yuva numaraları istemcininkidir
    static constexpr int kCostumeIndex[CostumeSlots] = {0, 1, 2, 3, 4, 5, 7, 8, 9};
    const auto fillSlots = [this](std::vector<ItemInfo>& list, const auto& slots, const int* indexes) {
        list.clear();
        for (size_t n = 0; n < slots.size(); ++n)
        {
            if (!slots[n].id)
                continue;
            ItemInfo item = MakeItemInfo(slots[n], LookupItem(slots[n].id, isKo1298));
            item.index = indexes ? indexes[n] : static_cast<int>(n);
            list.push_back(std::move(item));
        }
    };
    fillSlots(info.costume, costume, kCostumeIndex);
    fillSlots(info.magicBags, magicBags, nullptr);
    fillSlots(info.magicBagItems, magicBagItems, nullptr);

    info.bankKnown = bankKnown;
    if (bankKnown)
    {
        fillSlots(info.bank, bank, nullptr);
        info.bankUsed = int(info.bank.size());
        info.bankTotal = int(bank.size());
        info.bankGold = bankCoins;
        info.bankCapturedAt = bankCapturedAt;
    }
    info.vipStorageKnown = vipKnown;
    if (vipKnown)
    {
        fillSlots(info.vipStorage, vipStorage, nullptr);
        info.vipStorageCapturedAt = vipCapturedAt;
        info.vipStoragePasswordSet = vipPasswordSet;
        info.vipStoragePages.clear();
        for (size_t n = 0; n < VipStoragePages; ++n)
            info.vipStoragePages.push_back({vipPageUnlocked[n], vipPageExpiration[n]});
    }

    info.inventory.clear();
    info.inventoryTotal = int(inventory.size());
    info.hpPotions = info.mpPotions = info.arrows = info.wolves = 0;
    info.saleValue = info.saleValuePremium = 0;
    for (size_t n = 0; n < inventory.size(); ++n)
    {
        const auto& slot = inventory[n];
        if (!slot.id)
            continue;
        const ItemMeta meta = LookupItem(slot.id, isKo1298);
        ItemInfo item = MakeItemInfo(slot, meta);
        item.index = static_cast<int>(n);
        switch (meta.consumable)
        {
        case ConsumableKind::HpPotion: info.hpPotions += item.count; break;
        case ConsumableKind::MpPotion: info.mpPotions += item.count; break;
        case ConsumableKind::Arrow: info.arrows += item.count; break;
        case ConsumableKind::Wolf: info.wolves += item.count; break;
        default: break;
        }
        // Satış değeri: yalnız çantadaki trade edilebilir eşyalar (takılı ekipman ve bağlı/kısıtlı eşyalar sayılmaz)
        if (meta.known && Tradeable(meta, slot.flag))
        {
            info.saleValue += meta.sellPrice * item.count;
            info.saleValuePremium += meta.sellPricePremium * item.count;
        }
        info.inventory.push_back(std::move(item));
    }
    info.inventoryUsed = int(info.inventory.size());
}
