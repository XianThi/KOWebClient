#pragma once

#include "Game/CharacterState.h"
#include "Game/WorldState.h"

#include <array>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

// Yere düşen eşya kutuları (bundle) ve eşya kuralları. Eski WorldInteraction'dan aktarıldı.
//   RX WIZ_ITEM_DROP       [aktör u32][kutu u32][kalan yuva u8]          (konum aktörden alınır)
//   TX WIZ_BUNDLE_OPEN_REQ [kutu u32]  RX [kutu u32][durum u8] durum 1: 12 x [eşya u32][adet u16]
//   TX WIZ_ITEM_GET        [kutu u32][eşya u32][yuva u16]
//   RX WIZ_ITEM_GET        [durum u8] ... 1/2/5: [kutu u32][envanter yuvası u8][eşya u32][adet u16 (1,5)][toplam Noah u32]
// Noah eşya kimliği 900000000'dır.

constexpr uint32 kCoinItem = 900000000;

// Eşya kuralı (Web: item_rule_sets). disposition: keep | sell | protect | warehouse | delete
struct ItemRule
{
    uint32 itemId = 0;
    bool pickup = false;
    std::string disposition = "keep";
};

// Genel loot filtresi: eşleşen eşyalar toplanır (veya toplanmaz) ve son işlemi belirlenir.
// Boş bırakılan koşul her eşyaya uyar; tüm dolu koşullar sağlanmalıdır.
struct LootFilter
{
    std::string name;
    bool enabled = true;
    std::vector<uint32> itemIds;   // sabit eşya listesi (temel kimlik de eşleşir)
    int minUpgrade = 0;            // +N ve üstü
    std::vector<int> rarities;     // byMagicOrRare değerleri
    std::vector<int> kinds;        // byKind değerleri
    int64_t minPrice = 0;          // NPC satış fiyatı (adet) en az
    std::string nameContains;      // ad içinde (büyük/küçük harf duyarsız)
    bool pickup = true;
    std::string disposition = "keep";

    bool Matches(uint32 itemId, bool isKo1298 = false) const;
};

struct LootSettings
{
    bool enabled = false;
    bool coins = true;      // Noah her zaman toplanır
    bool pickupAll = false; // kural yoksa da topla
    float radius = 30;      // karakterin bu kadar yakınındaki kutular
    // Genel toplama koşulları (eski AutoLootSettings): eşya kuralı yoksa, filtrelerden önce denenir
    bool stackable = false; // tüm sayılabilir eşyalar (fiyat sınırına bakılmaz)
    bool unique = false;    // unique eşyalar (byMagicOrRare 4 / 12)
    int minUpgrade = 0;     // +N ve üstü eşyalar (0: kapalı)
    int64_t minPrice = 0;   // NPC satış fiyatı (premiumsuz, adet) bunun altındaki eşyalar kural yoksa toplanmaz
    bool farmAreaOnly = false; // yalnız asistanın farm alanındaki kutular
    // Parti loot senkronu: gidilen kutu parti sohbetinde duyurulur (@KOC1 sahiplen, @KOL1 bitti, @KOR1 bırakıldı),
    // başka üyenin sahiplendiği kutuya gidilmez
    bool partySync = false;
    // Re-Loot: denemesi tükenmiş toplanmamış kutu sayısı eşiği aşınca kutular yeniden denenir
    bool reLoot = false;
    int reLootThreshold = 5;
    nlohmann::json options = nlohmann::json::object(); // gelen seçenekler (kurallar yeniden gelince korunur)
    std::unordered_map<uint32, ItemRule> rules;
    std::vector<LootFilter> filters; // eşya kuralı yoksa sırayla denenir

    const LootFilter* MatchFilter(uint32 itemId, bool isKo1298 = false) const;

    // rules: [{itemId, pickup, disposition}], options: {enabled, coins, pickupAll, radius}
    static LootSettings FromJson(const nlohmann::json& rules, const nlohmann::json& options);
    const ItemRule* Find(uint32 itemId) const;
    bool WantsPickup(uint32 itemId, bool isKo1298 = false) const;
    std::string Disposition(uint32 itemId, bool isKo1298 = false) const;
};

struct LootBundle
{
    struct Item
    {
        uint32 id = 0;
        uint16 count = 0;
    };
    uint32 id = 0;
    uint32 actorId = 0;
    Position pos;
    uint8 slotsLeft = 0;
    int64_t seenAt = 0;
    int attempts = 0;
    int64_t retryAt = 0;
    bool opened = false;
    std::array<Item, 12> items{};
};

// Loot paketinin sonucu (karakterin bekleyen isteğini kapatmak için)
struct LootEvent
{
    enum class Kind : uint8_t { None, Dropped, Opened, OpenFailed, Taken, TakeFailed } kind = Kind::None;
    uint32 bundleId = 0;
    uint32 itemId = 0;
    uint8 status = 0; // 1298: 0x24 status (6=OPEN_TOO_FAST), 0x26 status (3/4=parti üyesi aldı, 7=çanta dolu)
};

class LootTracker
{
public:
    static constexpr int64_t kLifetimeMs = 50000; // Sunucu kutu ömrü ~60 sn; süresi dolmuş kutuya 0x24 atılmaz
    static constexpr int kMaxAttempts = 3;

    // 0x23 / 0x24 / 0x26; envanter ve Noah CharacterState'e işlenir. Okunamayan pakette false + error.
    bool Apply(Packet& packet, const WorldState& world, CharacterState& self, int64_t now, LootEvent& event, std::string* error);
    void Expire(int64_t now);
    void Clear() { m_bundles.clear(); }
    // Parti üyesi bir eşyayı aldığında kutudan düşer; kutu boşaldıysa true döner
    bool RemoveItem(uint32 bundleId, uint32 itemId);

    std::map<uint32, LootBundle>& Bundles() { return m_bundles; }
    const std::map<uint32, LootBundle>& Bundles() const { return m_bundles; }
    void Retire(uint32 bundleId) { m_bundles.erase(bundleId); }
    void Failed(uint32 bundleId, int64_t now, int64_t retryDelayMs);

private:
    std::map<uint32, LootBundle> m_bundles;
};

Packet MakeBundleOpenPacket(uint32 bundleId);
Packet MakeLootTakePacket(uint32 bundleId, uint32 itemId, uint16 slot, bool isKo1298 = false);
Packet MakeItemRemovePacket(uint8 slot, uint32 itemId, bool isKo1298 = false); // envanterden sil (WIZ_ITEM_REMOVE)
