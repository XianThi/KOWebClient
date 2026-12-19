#pragma once

#include "Game/WorldState.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

// NPC hizmetleri: satış, tamir, ikmal (satın alma) ve banka. Eski WorldInteraction / WorldAutomation'dan aktarıldı.
//   TX WIZ_NPC_EVENT  [1][npc u32][FFFFFFFF]            RX WIZ_TRADE_NPC / WIZ_REPAIR_NPC [grup u32]
//   TX WIZ_ITEM_TRADE alış [1][grup][npc][1][eşya u32][envanter yuvası u8][adet u16][sayfa u8][dükkan yuvası u8]
//                     satış [2][grup][npc][1][eşya u32][envanter yuvası u8][adet u16][0]
//   RX WIZ_ITEM_TRADE [durum u8] 1: [bakiye u32][ek u32], 0: [hata u8]
//   TX WIZ_ITEM_REPAIR [depo u8: 1 ekipman, 2 envanter][yuva u8][npc u32][eşya u32]   RX [durum u8][Noah u32]
//   TX WIZ_WAREHOUSE açma [1][npc u32]; yatırma [2][npc u32][eşya u32][sayfa u8][envanter yuvası u8][banka yuvası u8][adet u32]
//   RX WIZ_WAREHOUSE yatırma onayı [2][durum u8]
// Dükkanın ürün listesi pakette gelmez; ürünlerin sayfa/yuvası Data.db itemsell_table'dan bulunur.

// Hizmet NPC'si seçimi. NPC'nin oyun içi kimliği her oturumda değişir; hedef Data.db NpcPosition'dan bulunur:
//   nearest: bulunulan haritadaki o türden (NpcType) karaktere en yakın kayıt
//   fixed:   belirli bir NpcPosition kaydı
//   ssid:    çevreden seçilmiş NPC (prototip + bölge + konum)
struct ServiceNpc
{
    std::string mode = "nearest";
    int type = 0;          // nearest: NpcType (1 Misc/Rpr, 2 Premium Misc, 3 Banka, 4 Potcu)
    uint32 positionId = 0; // fixed
    uint16 ssid = 0;       // ssid
    uint16 zone = 0;
    Position pos;
    std::string name;
    bool Valid() const
    {
        return mode == "nearest" ? type > 0 : mode == "fixed" ? positionId > 0 : ssid != 0 && zone != 0;
    }
    // Aynı NPC'yi mi gösteriyor (satış ve tamir aynı NPC'deyse tek ziyarette yapılır)
    bool SameAs(const ServiceNpc& o) const
    {
        return mode == o.mode && type == o.type && positionId == o.positionId && ssid == o.ssid && zone == o.zone;
    }
};

// Çözülmüş hedef: harita, konum ve (görünürse eşleşen NPC'yi bulmak için) ad / prototip
struct ServiceTarget
{
    uint16 zone = 0;
    Position pos;
    std::string name;
    uint16 ssid = 0;
};
// Canlı NPC'yi hizmet türüne göre sınıflandırır (1 Sundries/RPR, 3 Banka, 4 Potçu, 0 diğer)
int ClassifyServiceNpcType(const NpcActor& npc);
// Hata durumunda boş optional ve error
std::optional<ServiceTarget> ResolveServiceNpc(const ServiceNpc& npc, uint16 zone, const Position& here, bool isKo1298,
    const std::unordered_map<uint32, NpcActor>& liveNpcs, std::string& error);
// Görünen NPC'lerden hedefe uyan (ad / prototip, kayıtlı konuma en yakın)
const NpcActor* MatchServiceNpc(const std::unordered_map<uint32, NpcActor>& npcs, const ServiceTarget& target);

struct SupplyItem
{
    uint32 itemId = 0;
    uint8 page = 0;      // dükkan sayfası
    uint8 shopSlot = 0;  // sayfadaki yuva
    int minCount = 0;    // bunun altına düşünce
    int targetCount = 0; // bu sayıya tamamlanır
};

struct ServiceSettings
{
    bool enabled = false;
    struct
    {
        bool enabled = false;
        ServiceNpc npc;
        std::vector<SupplyItem> items;
        bool repairOnVisit = false; // pot almaya gidince RPR de yapılır
    } supply;
    struct
    {
        bool enabled = false;
        ServiceNpc npc;
        int thresholdPercent = 20; // ekipman dayanıklılığı bu yüzdenin altına inince
        bool supplyOnVisit = false;    // RPR'ye gidince pot da alınır
        bool includeInventory = false; // çantadaki eşyalar da tamir edilir
    } repair;
    struct
    {
        bool enabled = false;
        ServiceNpc npc;
        bool allExceptProtected = false; // korunanlar (protect), bankaya gidecekler ve ikmal ürünleri dışında her şey satılır
    } sell;
    struct
    {
        bool enabled = false;
        ServiceNpc npc;
    } bank;
    int freeSlotsBelow = 2; // envanterde bundan az boş yer kalınca satış / banka
    // Yolculuk: gitmeden önce kasabaya dön (onaydan 2 sn sonra yürünür), farma dönmeden önce partiye yaz
    bool townBefore = false;
    bool chatBeforeReturn = false;
    std::string chatText = "444";

    static ServiceSettings FromJson(const nlohmann::json& j);
};

Packet MakeNpcOpenPacket(uint32 npcId, bool isKo1298 = false);
Packet MakeShopBuyPacket(uint32 groupId, uint32 npcId, uint32 itemId, uint8 inventorySlot, uint16 count, uint8 page, uint8 shopSlot, bool isKo1298 = false);
Packet MakeShopSellPacket(uint32 groupId, uint32 npcId, uint32 itemId, uint8 inventorySlot, uint16 count, bool isKo1298 = false);
Packet MakeRepairPacket(uint8 storage, uint8 slot, uint32 npcId, uint32 itemId, bool isKo1298 = false);
Packet MakeWarehouseOpenPacket(uint32 npcId, bool isKo1298 = false);
Packet MakeWarehouseDepositPacket(uint32 npcId, uint32 itemId, uint8 page, uint8 inventorySlot, uint8 bankSlot, uint32 count, bool isKo1298 = false);
