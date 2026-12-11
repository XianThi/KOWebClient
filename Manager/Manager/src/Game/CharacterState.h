#pragma once

#include "Game/CharacterInfo.h"
#include "Net/Packet.h"

#include <array>
#include <string>

// Oyun içi karakter durumu (ManagerApp CharacterState okuyucularından aktarıldı).
// WIZ_MYINFO tam durumu, *_CHANGE paketleri ise tek alanları günceller; CharacterInfo bu durumdan üretilir.
struct ItemSlot
{
    uint32 id = 0;
    int16 durability = 0;
    int16 count = 0;
    uint8 flag = 0;
    uint32 uniqueId = 0;
    uint32 expiration = 0;
};

struct CharacterState
{
    static constexpr size_t EquipmentSlots = 14;
    static constexpr size_t InventorySlots = 28;
    static constexpr size_t CostumeSlots = 9;     // MYINFO kozmetik sırası; istemci yuvaları 0,1,2,3,4,5,7,8,9
    static constexpr size_t MagicBagSlots = 3;    // magic bag'lerin takıldığı ek ekipman yuvaları
    static constexpr size_t MagicBagItemSlots = 36; // 3 çanta x 12 yuva
    static constexpr size_t BankSlots = 192;        // 8 sayfa x 24
    static constexpr size_t VipStorageSlots = 192;  // 4 sayfa x 48
    static constexpr size_t VipStoragePages = 4;

    bool isKo1298 = false;
    bool loaded = false; // MYINFO alındı mı
    uint32 id = 0;
    std::string name;
    uint8 nation = 0;
    uint8 race = 0;
    int16 classId = 0;
    uint8 level = 0;
    uint64 experience = 0, maxExperience = 0;
    int hp = 0, maxHp = 0;
    int mp = 0, maxMp = 0;
    uint32 weight = 0, maxWeight = 0; // onda bir birim (istemci /10 gösterir)
    uint32 coins = 0;
    bool premium = false;
    // Skill puanları: [0] dağıtılmamış, [5..8] ağaçlar (5-7 meslek ağaçları, 8 usta)
    std::array<uint8, 9> skillPoints{};
    int16 freeStatPoints = 0;
    // Klan (MYINFO) ve unvanlar (MYINFO sonundaki 2 x u16: kapak unvanı, yetenek unvanı)
    int16 clanId = 0;
    int16 clanMarkVersion = 0;
    std::string clan;
    uint16 coverTitle = 0;
    uint16 abilityTitle = 0;
    // STR, HP, DEX, INT, MP: temel değer ve eşya/buff katkısı (MYINFO, WIZ_STAT_POINT_CHANGE)
    std::array<uint8, 5> stats{};
    std::array<uint8, 5> statBonus{};
    std::array<ItemSlot, EquipmentSlots> equipment{};
    std::array<ItemSlot, InventorySlots> inventory{};
    std::array<ItemSlot, CostumeSlots> costume{};
    std::array<ItemSlot, MagicBagSlots> magicBags{};
    std::array<ItemSlot, MagicBagItemSlots> magicBagItems{};

    // Depolar: oyunda açıldıklarında sunucunun gönderdiği son görüntü (Manager depo açmaz, yalnızca okur)
    bool bankKnown = false;
    uint32 bankCoins = 0;
    int64_t bankCapturedAt = 0; // unix ms
    std::array<ItemSlot, BankSlots> bank{};
    bool vipKnown = false;
    bool vipPasswordSet = false;
    int64_t vipCapturedAt = 0;
    std::array<bool, VipStoragePages> vipPageUnlocked{};
    std::array<uint32, VipStoragePages> vipPageExpiration{};
    std::array<ItemSlot, VipStorageSlots> vipStorage{};

    // Paketi okur ve durumu günceller. İlgisiz opcode'da false döner; okunamayan pakette
    // false döner ve error doldurulur (durum değişmez).
    bool Apply(Packet& packet, std::string* error = nullptr);

    // Web'deki Karakter tablosu alanlarını doldurur (kimlik, EXP %, HP/MP, ağırlık, Noah, eşyalar).
    void Fill(CharacterInfo& info) const;
};
