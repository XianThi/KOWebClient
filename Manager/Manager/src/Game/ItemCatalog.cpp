#include "Game/ItemCatalog.h"
#include "Data/GameData.h"

#include <algorithm>

ItemMeta LookupItem(uint32_t itemId, bool isKo1298)
{
    ItemMeta meta;
    const uint32_t basicId = itemId / 1000 * 1000;
    const uint32_t extensionId = itemId / 1000000000 * 1000 + itemId % 1000;

    const auto& data = GameData::Get(isKo1298);
    const auto& basics = data.itemBasics;
    const auto basic = std::lower_bound(basics.begin(), basics.end(), basicId,
        [](const ItemBasicRow& row, uint32_t id) { return row.id < id; });
    if (basic == basics.end() || basic->id != basicId)
        return meta;

    // Uzantı yalnızca eşyanın kendi grubunda (Item_Ext_<ExtIndex>_us) ExtID ile doğrudan bulunur
    const ItemExtRow* ext = isKo1298 ? data.FindItemExtExact(itemId) : nullptr;
    if (!ext)
        ext = data.FindItemExt(basic->extIndex, extensionId);
    if (!ext)
        return meta;
    if (ext->owner != 0 && ext->owner != basicId)
        return meta;

    meta.known = true;
    meta.maxDurability = basic->maxDurability + ext->durability;
    meta.stackable = basic->countable == 1 || basic->countable == 3;
    meta.consumable = static_cast<ConsumableKind>(basic->consumable);

    // Fiyat: temel * çarpan (işaretli 32 bit); saleType 1 tam fiyat, aksi halde premiumsuz /6, premiumlu /4
    const int32_t product = static_cast<int32_t>(static_cast<uint32_t>(basic->price) * static_cast<uint32_t>(ext->multiplier));
    const int64_t base = std::max<int32_t>(0, product);
    meta.buyPrice = base;
    meta.kind = basic->kind;
    meta.needRace = basic->needRace;
    // Web tooltips.js restriction(): 9xxxxxxxx yerel ID'ler ve bu byNeedRace değerleri trade edilmez
    switch (basic->needRace)
    {
    case 20: case 50: case 70: case 71: case 73: case 76: case 77: meta.tradeable = false; break; // 74: bir kez trade (durum 16 = kullanıldı)
    default: meta.tradeable = itemId % 1000000000 < 900000000; break;
    }
    meta.rarity = int(ext->rarity);
    if (basic->saleType == 1)
        meta.sellPrice = meta.sellPricePremium = base;
    else
    {
        meta.sellPrice = std::max<int64_t>(1, base / 6);
        meta.sellPricePremium = std::max<int64_t>(1, base / 4);
    }

    // Ad: benzersiz eşyalarda uzantı adı, diğerlerinde (+N) eki
    const unsigned rarity = ext->rarity;
    meta.name = basic->name;
    if (rarity == 3 || rarity == 4 || rarity == 6 || rarity == 12)
        meta.name = ext->name;
    else if (rarity != 7 && rarity != 8 && rarity != 9)
    {
        const unsigned upgrade = rarity == 11 ? ext->upgrade : extensionId % 10;
        meta.upgrade = int(upgrade);
        if (upgrade)
            meta.name += "(+" + std::to_string(upgrade) + ")";
        else if (rarity != 0 && rarity != 11)
        {
            meta.name += "(+10)";
            meta.upgrade = 10;
        }
    }
    return meta;
}

bool Tradeable(const ItemMeta& meta, uint8_t flag)
{
    if (!meta.tradeable || flag == 4 || flag == 8 || flag == 12)
        return false;
    return !(meta.needRace == 74 && flag == 16);
}
