#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Oyun içi karakter verileri. Paket işleyicileriniz (HandleGamePacket vb.) bu alanları doldurur;
// Web'deki "Karakter tablosu" sayfası bu verileri gösterir.
// Özet alanlar her durum (status) mesajında, eşya listeleri ise istek üzerine (player.details) gönderilir.
struct ItemInfo
{
    uint32_t id = 0;
    std::string name;
    uint32_t count = 1;
    int durabilityPercent = -1; // -1: bilinmiyor / dayanıklılığı olmayan eşya
    std::string slot;           // ekipman için yuva adı
    int index = -1;             // pencere içindeki yuva numarası (-1: bilinmiyor)
    int durabilityRaw = -1;     // ham dayanıklılık (tamir fiyatı için; -1: yok)
    uint32_t flag = 0;          // eşya durumu (kiralık, bağlı, mühürlü...)
    uint32_t expiration = 0;    // süre sonu (unix saniye; 0: yok)
};

struct CharacterInfo
{
    // Kimlik
    std::string characterName; // oyundaki karakter adı (oyuncu adı hesap adıdır)
    std::string race;      // Örn: "El Morad Male"
    std::string className; // Örn: "Ranger"
    std::string nation;
    int level = 0;
    double expPercent = 0.0;

    // Konum / durum
    std::string zone;      // Kanal / bölge
    std::string status;    // Örn: "Farm aktif · Her şey stabil"
    std::string statusLevel = "ok"; // ok | warn | error | idle (renk için)
    int64_t gameStartedAt = 0;      // Oyun oturumu başlangıcı (unix ms); 0: oyunda değil

    // Can / mana
    int hp = 0, maxHp = 0;
    int mp = 0, maxMp = 0;

    // Envanter / tedarik
    int inventoryUsed = 0;
    int inventoryTotal = 28;
    double weight = 0.0;
    double maxWeight = 0.0;
    int hpPotions = 0;
    int mpPotions = 0;
    int arrows = 0;
    int wolves = 0;

    // Para
    int64_t gold = 0;            // Üzerindeki Noah
    int64_t saleValue = 0;       // Satış değeri (premiumsuz)
    int64_t saleValuePremium = 0;

    // Banka (son açılıştaki görüntü)
    bool bankKnown = false;
    int bankUsed = 0;
    int bankTotal = 0;
    int64_t bankGold = 0;
    int64_t bankCapturedAt = 0;

    // VIP depo (son açılıştaki görüntü)
    struct VipPage
    {
        bool unlocked = false;
        uint32_t expiration = 0; // unix saniye
    };
    bool vipStorageKnown = false;
    bool vipStoragePasswordSet = false;
    int64_t vipStorageCapturedAt = 0;
    std::vector<VipPage> vipStoragePages;

    // Savaş
    std::string lastTarget;
    int lastTargetLevel = 0;

    // Listeler
    std::vector<ItemInfo> equipment;
    std::vector<ItemInfo> inventory;
    std::vector<ItemInfo> bank;
    std::vector<ItemInfo> costume;       // kozmetik yuvaları (istemci yuva numarasıyla)
    std::vector<ItemInfo> magicBags;     // takılı magic bag'ler (0..2)
    std::vector<ItemInfo> magicBagItems; // çanta içerikleri (çanta * 12 + yuva)
    std::vector<ItemInfo> vipStorage;    // VIP depo (sayfa * 48 + yuva)

    nlohmann::json SummaryJson() const;   // status mesajı için (ekipman dahil, envanter/banka listesi hariç)
    nlohmann::json DetailsJson() const;   // tam veri
    // Test ve harici kaynaklar için: JSON'daki alanları uygular (bilinmeyen alanlar yok sayılır).
    void ApplyJson(const nlohmann::json& j);
};
