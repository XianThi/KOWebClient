#pragma once

#include <cstdint>
#include <string>

// Eşya kataloğu Data.db (Item_Org_us + ExtIndex başına Item_Ext_<n>_us) tablolarından gelir; bkz. Data/GameData.h.

enum class ConsumableKind : uint8_t
{
    None = 0,
    HpPotion = 1,
    MpPotion = 2,
    Arrow = 3,
    Wolf = 4,
};

struct ItemMeta
{
    bool known = false;
    std::string name;
    int maxDurability = 0;
    bool stackable = false;
    ConsumableKind consumable = ConsumableKind::None;
    int64_t sellPrice = 0;        // premiumsuz NPC satış fiyatı (adet başına)
    int64_t sellPricePremium = 0; // premiumlu
    int64_t buyPrice = 0;         // NPC alış fiyatı (temel * çarpan)
    int upgrade = 0;              // artı seviyesi (+N)
    int rarity = 0;               // byMagicOrRare (uzantı)
    int kind = 0;                 // byKind (eşya türü)
    int needRace = 0;             // byNeedRace (ticaret kısıtlaması)
    bool tradeable = true;        // eşya türü trade edilebilir mi (anlık bağlılık durumu ayrıca: Tradeable)
};

// Kaynaktaki metadataFor + npcSaleMetadata hesabı. Bilinmeyen eşyada known=false döner.
ItemMeta LookupItem(uint32_t itemId, bool isKo1298 = false);

// Trade edilebilirlik: tür kısıtlaması + anlık durum (4/12 mühürlü, 8 karaktere bağlı, 74'te 16 hakkı kullanılmış)
bool Tradeable(const ItemMeta& meta, uint8_t flag);
