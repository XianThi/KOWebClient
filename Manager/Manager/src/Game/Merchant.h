#pragma once

// ============================================================================
//  Pazar (merchant): çevredeki satış / alış pazarları, ziyaret edilen satış pazarı ve karakterin kendi satış pazarı.
//  Paketler (eski ManagerApp WorldInteraction.cpp / NativeMerchantPreview.cpp / CharacterState.cpp ile doğrulanmış):
//    RX WIZ_MERCHANT_INOUT 1 [sayı i16] n x [id u32][alış u8][bayrak u8]            pazar listesi
//    RX WIZ_MERCHANT_INOUT 2 [id u32][yuva maskesi u16] ...                           vitrin değişimi
//    TX WIZ_MERCHANT 0x31 [sahip u32]  RX [0x31][durum u8] 1: [sahip u32][alış u8][bayrak u8] 4|8 x [eşya u32]
//    TX 5 [sahip u32]                  RX 5 [durum i16] 1: [sahip u32] 12 x [eşya u32][adet u16][dayanıklılık i16][fiyat u32][benzersiz u32](...)
//    TX 6 [eşya u32][adet u16][pazar yuvası u8][envanter yuvası u8]  RX 6 [durum i16] 1: [eşya u32][kalan u16][pazar yuvası u8][envanter yuvası u8]
//    TX 8 (ziyareti kapat)             RX 8 [sonuç u16]
//    Kendi pazarı: TX 1 aç, 3 [eşya u32][adet u16][fiyat u32][envanter u8][pazar u8], 4 [pazar u8], 7 [başlık str16], 2 kapat
//                  RX 1 [durum i16], 3 [durum i16] 1: [eşya u32][adet u16][dayanıklılık i16][fiyat u32][envanter u8][pazar u8],
//                     4 [durum i16] 1: [pazar u8], 7 [durum i16] 1: [başlık str16][sahip u32][bayrak u8](kendisiyse 4|8 x eşya u32),
//                     2 [sahip u32] (pazar kapandı)
//  Alış pazarı açma ve alış pazarına satış eski projede de doğrulanmamıştır; burada da yoktur.
// ============================================================================

#include "Net/Packet.h"

#include <array>
#include <string>
#include <unordered_map>

constexpr size_t kMerchantSlots = 12;
constexpr size_t kMerchantVitrine = 8;

struct MerchantPresence
{
    uint32 id = 0;
    bool buying = false;
    uint8 flags = 0;                                    // (flags & 7) != 0: 8 yuvalı vitrin
    std::array<uint32, kMerchantVitrine> vitrine{};     // önizlemede görünen eşyalar
    bool previewKnown = false;
    int64_t previewAttemptAt = 0;
    std::string title;                                  // sub 7 yayınından (biliniyorsa)
};

struct MerchantRow
{
    uint32 itemId = 0;
    uint16 count = 0;
    int16 durability = 0;
    uint32 price = 0;
    uint8 inventorySlot = 0; // yalnız kendi pazarında
};

// Ziyaret edilen satış pazarı (sub 5 listesi)
struct MerchantVisit
{
    uint32 ownerId = 0;
    std::string stage;       // "" | approaching | loading | open
    std::array<MerchantRow, kMerchantSlots> rows{};
    int64_t waitUntil = 0;
    std::string status;
    // Bekleyen alım
    bool buying = false;
    uint8 buySlot = 0, buyInventory = 0;
    uint16 buyCount = 0;
};

// Karakterin kendi satış pazarı
struct OwnMerchant
{
    std::string stage;       // "" | opening | draft | selling
    std::array<MerchantRow, kMerchantSlots> rows{};
    std::string title;
    bool pending = false;
    int64_t waitUntil = 0;
    std::string status;
};

struct MerchantBoard
{
    uint16 zone = 0;
    std::unordered_map<uint32, MerchantPresence> merchants;
    MerchantVisit visit;
    OwnMerchant own;
    int64_t previewPending = 0;  // 0x31 yanıtı beklenen sahip (0: yok)
    int64_t previewSentAt = 0;
};
