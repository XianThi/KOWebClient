#pragma once

#include "Net/Packet.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

// Oyun içi dünya: karakterin konumu/bölgesi, ölüm durumu, seçili hedef ve çevredeki aktörler.
// Paket okuyucuları eski ManagerApp CharacterState / NativeTarget / NativeLifeCycle / NativeZoneTransition'dan aktarıldı.
// Yalnızca karakter strand'inde değiştirilir; Web'e Summary/DetailJson ile verilir.

struct Position
{
    float x = 0, y = 0, z = 0;
};

struct NpcActor
{
    uint32 id = 0;
    uint16 ssid = 0;      // prototip (mob_us / NPC_us dwID)
    uint8 kind = 0;       // 1: yaratık, diğerleri NPC
    uint8 type = 0;       // NPC türü (15: adı pakette gelir)
    uint8 nation = 0;
    uint8 level = 0;
    uint32 sellingGroup = 0;
    uint8 objectType = 0;
    bool boss = false;
    float size = 1;       // gövde boyu (yakın dövüş menzili)
    Position pos;
    float speed = 0;
    std::string name;
    bool dead = false;

    // Tür 15: adı pakette gelen özel NPC (oyuncunun evcil hayvanı vb.); yaratık bayrağı taşısa da saldırılmaz
    // objectType != 0 (kapı/anvil/bayrak) veya sellingGroup > 0 (satıcı NPC) asla canavar değildir
    bool IsSpecial() const { return type == 15; }
    bool IsMonster() const { return kind == 1 && !IsSpecial() && objectType == 0 && sellingGroup == 0; }
};

struct UserActor
{
    struct VisibleItem
    {
        uint32 id = 0;
        int16 durability = 0;
        uint8 flag = 0;
    };
    uint32 id = 0;
    std::string name;
    std::string clan;
    int16 clanId = 0;
    uint8 clanGrade = 0;
    int16 clanMarkVersion = 0;
    uint8 fame = 0;          // klandaki rütbe (1: klan lideri)
    uint8 nationalRank = 0;  // ulusal sıralama (0: yok)
    uint8 nationalRankType = 0;
    uint8 authority = 0;
    std::array<VisibleItem, 8> equipment{};  // görünen ekipman (6 sağ el, 7 sol el)
    std::array<VisibleItem, 9> cosmetics{};  // kostüm (istemci yuvaları 0,1,2,3,4,5,7,8,9)
    // Duruş / durum (kayıttaki durum baytı ve WIZ_STATE_CHANGE yayınları)
    bool dead = false;
    bool sitting = false;
    bool blinking = false;   // doğuş / ışınlanma koruması
    bool invisible = false;
    uint16 coverTitle = 0;      // kayıttaki 344 / WIZ_STATE_CHANGE tür 14
    uint32 transformModel = 0;  // kayıttaki 2A0: dönüşüm modeli (0 yok)
    uint8 nation = 0;
    uint8 level = 0;
    uint8 race = 0;
    int16 classId = 0;
    Position pos;
    // 1298: WIZ_REQ_USERIN / WIZ_USER_INOUT içinde gelen pazar önizlemesi
    bool merchantOpen = false;
    bool merchantBuying = false;
    std::string merchantTitle;
    std::array<uint32, 4> merchantVitrine{};
};

// WIZ_TARGET_HP yanıtı
struct TargetInfo
{
    int32 id = -1;   // -1: hedef yok
    bool hpKnown = false;
    int32 hp = 0;
    int32 maxHp = 0;
    int64_t updatedAt = 0; // steady ms
};

// Aktif buff (WIZ_MAGIC_PROCESS aşama 3 kendine 4. tür skill; aşama 5 ile biter)
struct ActiveBuff
{
    uint32 skillId = 0;
    int64_t startedAt = 0; // steady ms
    int64_t expiresAt = 0; // 0: süre bilinmiyor (sunucunun bitiş paketi beklenir)
    int moveSpeed = 100;   // BUFF_SPEED (6) / BUFF_SPEED2 (40) hareket hızı yüzdesi (100 normal, 150 Swift, 200 Light Feet)
};

// WIZ_MAGIC_PROCESS olayı (aşama 1-5)
struct MagicEvent
{
    uint8 phase = 0;
    uint32 skillId = 0;
    int32 caster = -1;
    int32 target = -1;
    uint8 buffType = 0;     // aşama 5
    int32 data1 = 0;        // aşama 3: TYPE4_DATA_RESULT (1 = tuttu)
    int32 data3 = 0;        // aşama 3: süre (sn) | aşama 4: failReason
    int32 data4 = 0;        // aşama 4: failDetail (3 = SAME_EFFECT)
    int32 failReason = 0;   // aşama 4 (veri[3])
};

// WIZ_ATTACK yanıtı: sonuç 1 vuruldu, 2 öldü, diğerleri ıska/geçersiz
struct AttackEvent
{
    uint8 result = 0;
    uint32 attacker = 0;
    uint32 target = 0;
};

// Dünya paketi işlendikten sonra karakterin göndermesi gerekenler (bölge isteği, bölge onayı)
struct WorldReply
{
    std::vector<Packet> packets;
    bool zoneChanged = false;
    bool died = false;
    bool respawned = false;
    bool relocated = false;     // sunucu konumu değiştirdi (ışınlanma / hareket düzeltmesi): yürüyüş iptal
    bool heightPending = false; // ışınlanmada yükseklik gelmedi (FFFF): bake'ten bulunur
    std::optional<MagicEvent> magic;
    std::optional<AttackEvent> attack;
    uint32 actorDied = 0;       // ölen başka aktör
    uint32 npcSpawned = 0;      // yeni doğan / görüşe giren canlı canavar (anlık tepki)
    bool targetDied = false;    // ölen aktör seçili hedefti: hedef bırakıldı (target.id -1)
};

// Ölen boss kaydı (Web filo boss takipçisi için)
struct BossKillRecord
{
    uint32 seq = 0;
    uint32 id = 0;
    uint16 ssid = 0;
    std::string name;
    uint16 zone = 0;
    Position pos;
};

struct WorldState
{
    static constexpr size_t MaxActors = 4096;

    bool isKo1298 = false;
    uint32 selfId = 0;
    uint16 zone = 0;
    int16 zoneInstance = 0; // bölge geçişindeki örnek (40-44 ve 1000 bölgelerinin bake anahtarında kullanılır)
    int16 zoneAbility = -1; // WIZ_ZONEABILITY 1 düşmanlık modu (-1 bilinmiyor); Web NPC dost / düşman rengini buna göre seçer
    Position pos;
    bool positionKnown = false;
    bool dead = false;
    bool blinking = false;  // doğuş koruması (WIZ_STATE_CHANGE tür 3 değer 4)
    bool invisible = false;
    int32 coverTitle = -1;       // WIZ_STATE_CHANGE tür 14 ile gelen kapak unvanı (-1: MYINFO'daki geçerli)
    uint32 transformSkill = 0;   // dönüşüm (6. tür skill) etkinse skill kimliği
    int64_t transformUntil = 0;  // steady ms (0: süre bilinmiyor)
    uint32 killerId = 0;
    TargetInfo target;
    std::unordered_map<uint8, ActiveBuff> buffs; // buffType -> buff
    std::unordered_map<uint32, NpcActor> npcs;
    std::unordered_map<uint32, UserActor> users;
    std::vector<uint32> pendingUsers; // bölgede olup kaydı istenmemiş oyuncular
    std::vector<uint32> pendingNpcs;
    std::vector<uint32> regionUsers;
    std::vector<BossKillRecord> bossKills; // son ölen boss'lar (en fazla 16)
    uint32 bossKillSeq = 0;
    uint64 revision = 0; // her değişiklikte artar; Web özetinde kullanılır

    // Dünya paketi mi? (opcode tablosu bu listeyle kurulur)
    static const std::vector<uint8>& Opcodes();

    // Paketi uygular. Tanınmayan alt kodda false döner; okunamayan pakette false + error (durum değişmez).
    bool Apply(Packet& packet, WorldReply& reply, std::string* error = nullptr);

    // Karakter seçimi / oyuna giriş: yeni bölgede dünya sıfırlanır
    void Reset(uint32 self, uint16 zoneId, Position at);
    // Bekleyen kayıt isteklerini paket olarak verir (oyuncu 200, NPC 999'luk gruplar)
    void TakeRegionRequests(std::vector<Packet>& out);

    nlohmann::json SummaryJson() const;
    nlohmann::json DetailJson() const;
};

Packet MakeTargetSelectPacket(int32 targetId, bool force, bool isKo1298 = false);
Packet MakeRespawnPacket();
Packet MakeTownPacket();
