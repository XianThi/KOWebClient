#pragma once

#include "Game/CharacterState.h"
#include "Game/WorldState.h"

#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct SkillRow;

// Savaş asistanı: profil (Web'den assistant.configure) + karar. Paket göndermez; her tick'te en fazla bir niyet
// (Intent) üretir, karakter niyeti el ile kullanılan eylemlerle aynı doğrulanmış yoldan uygular.
// Sıra (eski AutomationController.tick): ölüm -> iksir -> (büyü sürüyorsa bekle) -> buff -> hedef -> yaklaşma ->
// skill / normal vuruş -> farm merkezine dönüş.

struct AssistantProfile
{
    struct Potion
    {
        bool enabled = false;
        int threshold = 50; // yüzde
        uint32 itemId = 0;  // 0: envanterdeki en küçük yeterli iksir
    };
    // Kendine skill satırı (eski selfSkills): buff yuvası boşsa (buff), HP / MP yüzdesi eşiğin altındaysa (hp / mp,
    // iyileştirme ve MP yenileme), ya da belirli aralıkla (interval)
    struct Buff
    {
        uint32 skillId = 0;
        bool enabled = true;
        std::string mode = "buff"; // buff | hp | mp | interval
        int threshold = 50;        // hp / mp: yüzde
        int intervalSeconds = 60;  // interval
    };
    struct Attack
    {
        bool enabled = false;
        std::vector<uint32> skillIds;
        std::vector<uint32> debuffSkillIds; // Priest DB debuff skilleri (Malice, Torment, Parasite, Massive vb.) — hedef bazlı takip + resist retry
        std::string order = "configured"; // configured | round-robin | longest-cooldown | random
        std::string selectionMode = "automatic"; // automatic | manual (yalnızca seçili hedef) | leader (liderin hedefi)
        int skillIntervalMs = 300;        // iki skill arasında en az
        bool basicAttack = true;
        int basicIntervalMs = 0;          // normal vuruş aralığı (0: silah hızı)
        bool approach = true;             // hedef menzil dışındaysa yürü
        float radius = 30;                // hedef arama yarıçapı (merkezden)
        std::string monsterFilter = "all"; // all | allow | deny
        std::vector<uint16> monsterIds;    // SSID (mob_us)
        bool returnToCenter = true;        // hedef yokken farm merkezine dön
        bool hasCenter = false;            // false: asistan başladığı yer merkez olur
        Position center;
        // Avlanma alanı: daire (merkez + yarıçap) ya da dikdörtgen [x1, z1, x2, z2] (merkezi dikdörtgenin ortası)
        bool hasRect = false;
        float rect[4] = {0, 0, 0, 0};
        // Yasak bölgeler: içindeki yaratıklara saldırılmaz
        struct Zone
        {
            float x = 0, z = 0, radius = 5;
        };
        std::vector<Zone> avoid;
        bool avoidSteal = true;            // başka bir oyuncunun (parti dışı) son 10 sn'de vurduğu yaratığa saldırma
        // KS modu: skill aralığı beklenmez, loot kutusu beklenmeden sonraki yaratığa geçilir (kutular boşta toplanır)
        bool ksMode = false;
        bool kite = false;        // skill beklerken hedeften menzil içinde uzaklaş (farm alanında)
        bool reposition = false;  // menzil dışındaki hedefe değil yaratık grubunun ortasına yaklaş
        bool spawnAoe = false;    // doğuş süresi ölçülen yaratıkların doğacağı yere yer AoE'si
        std::string aoeMode = "target"; // target | cluster (en yoğun yaratık kümesinin ağırlık merkezi)
        int aoeMinMobs = 1;             // alan büyüsü atmak için yarıçapta en az kaç yaratık olmalı
        bool combo35 = false;           // Okçu 3'lü (515) + 5'li (555) yakın mesafe dönüşümlü kombo
        bool pvpEnabled = false;        // Otomatik PvP (karşı ırk oyunculara saldırı; 0x5E sub=1 neutral bölgede kapalı)
        std::string pvpPriority = "pvp_first"; // pvp_first | nearest | pvp_only
        // Sabit noktaya yer AoE'si: skill hazır olunca, noktanın yakınında yaratık varsa
        struct Point
        {
            uint32 skillId = 0;
            float x = 0, z = 0;
        };
        std::vector<Point> points;
    };
    struct Death
    {
        bool respawn = true;
        bool returnToFarm = true;
        bool chat = false;           // dirildikten sonra blink geçince partiye yaz (eski deathReturnChat)
        std::string chatText = "444";
    };
    // Rogue Minor (sınıf*1000+705): HP eşiğin altına inince
    struct Minor
    {
        bool enabled = false;
        int threshold = 70;
        int intervalMs = 1500;
    };
    // İksir yokken oturup dinlenme (WIZ_STATE_CHANGE 1/2): HP (enabled) / MP (mp) eşiğin altındaysa ve o türden iksir
    // yoksa oturur, ikisi de standAbove'a gelince kalkar. Boştayken oturma: hedef yokken idleSeconds sonra oturur.
    struct Rest
    {
        bool enabled = false;
        int hpBelow = 40;
        bool mp = false;
        int mpBelow = 30;
        int standAbove = 90;
        bool idle = false;
        int idleSeconds = 3;
    };
    struct Party
    {
        bool heal = false;          // HP'si eşiğin altındaki üyeyi iyileştir
        int healThreshold = 60;
        uint32 healSkill = 0;       // 0: sınıfın en güçlü iyileştirmesi
        bool groupHeal = true;      // 2+ üye eşik altındaysa Grup Heal (557/560)
        uint32 groupHealSkill = 0;  // 0: otomatik (557/560)
        bool emergencyHeal = true;  // üye <%35 ise acil Complete Heal (554)
        std::vector<uint32> buffs;  // üyelere (ve kendine) belirli aralıkla
        int buffRefreshSeconds = 0; // 0: skill süresi (yoksa 60 sn)
        bool follow = false;        // lideri takip et
        float followDistance = 4;
        bool followSpread = false;  // dağınık takip (liderin etrafında doğal konumlanma)
        bool assist = false;        // liderin hedefine saldır
        // Üyeye özel iyileştirme eşiği (ad -> yüzde); listede olmayanlar healThreshold kullanır
        struct HealRow
        {
            std::string name;
            int threshold = 60;
        };
        std::vector<HealRow> healMembers;
        bool cure = false;          // kendindeki ve üyelerdeki zehir / laneti sınıfın cure skill'iyle temizle
        bool partyCure = true;      // 2+ debuff'lı üye varsa Parti Cure (Bless of God 671)
    };
    // Koşu hızına ek (eski speedBooster): yürüyüş hızı ve tahmin bu oranda artar
    struct Speed
    {
        bool enabled = false;
        int percent = 25; // 0-100
    };
    // Farmda düşen daha iyi eşyaları otomatik giyme (ırk, sınıf, job ve temel stat kontrolü ile)
    struct AutoEquip
    {
        bool enabled = false;
        bool armor = true;          // zırh ve takılar (kafa, göğüs, pantolon, eldiven, bot, küpe, kolye, yüzük, kemer)
        bool weapons = true;        // silahlar (sınıf ve silah türüne uyumlu)
        bool sameWeaponType = true; // elde silah varsa yalnızca aynı silah kategorisi ve el tipiyle (1H/2H) değiştir
    };

    bool enabled = false;
    Potion hp, mp;
    std::vector<Buff> buffs;
    Attack attack;
    Death death;
    Minor minor;
    Rest rest;
    Party party;
    Speed speed;
    AutoEquip autoEquip;
    bool useGenie = false; // av sunucu Genie'sinde: asistan Genie'yi başlatır / şarj eder, ölümü ve dönüşü yönetir

    // Hatalı alanda std::runtime_error fırlatır
    static AssistantProfile FromJson(const nlohmann::json& j);
    nlohmann::json ToJson() const;
};

struct AssistantIntent
{
    enum class Kind : uint8_t
    {
        None,
        Respawn,
        UseItem,      // itemId
        CastSkill,    // skillId, targetId (-1: kendisi/yer)
        SelectTarget, // targetId
        BasicAttack,  // targetId
        MoveTo,       // position
        StopMoving,
        Sit,
        Stand,
        Chat,         // text (parti sohbeti)
    };
    Kind kind = Kind::None;
    uint32 skillId = 0;
    uint32 itemId = 0;
    int32 targetId = -1;
    Position position;
    std::string text;
    bool aim = false;   // CastSkill: position'a yer skill'i
    bool force = false; // SelectTarget: aynı hedef yeniden seçilir (HP yanıtı gelmedi)
    std::string reason; // Web'de görünen durum
};

// Asistanın karar verirken okuduğu anlık durum (karakter strand'inde doldurulur)
struct AssistantContext
{
    const CharacterState& self;
    const WorldState& world;
    int64_t now = 0;              // steady ms
    bool moving = false;
    bool manualMoving = false;    // el ile / şablon / NPC yürüyüşü sürerken parti takibi bölemez
    bool leaderOnTrip = false;    // parti lideri satış/tamir/ikmal/banka gezisindeyken takip duraklatılır
    bool casting = false;
    bool basicReady = false;
    float attackRange = 2;        // silah menzili (metre; hedef boyutları dahil)
    std::string pausedFor;        // boş değilse (loot, hizmet gezisi) yalnızca ölüm ve iksir işlenir
    std::function<bool(uint32 skillId)> skillReady;  // bekleme süresi bitti, MP/seviye yeterli
    std::function<bool(uint32 itemId)> itemReady;    // eşya skill'inin bekleme süresi bitti
    // Parti: üyeler (konumu biliniyorsa), lider, liderin hedefi (aynı Manager'daki karakterden)
    struct Member
    {
        uint32 id = 0;
        std::string name;
        int hp = 0, maxHp = 0;
        bool leader = false;
        bool visible = false;
        Position pos;
        uint8 effects = 0; // olumsuz etki bitleri
    };
    std::vector<Member> party;
    bool sitting = false;
    int32 leaderTarget = -1;
    std::function<uint32()> bestHealSkill;            // sınıfın kullanılabilir en güçlü iyileştirmesi (0: yok)
    std::function<uint32(uint32 ceilingSkill)> healLadderSkill; // MP yetmezse seçili tavanın altındaki en güçlü tekli heal
    std::function<uint32(uint32 preferredSkill)> groupHealSkill; // Grup Heal (557 / 560)
    std::function<uint32()> completeHealSkill;        // Acil Complete Heal (554)
    std::function<uint32()> partyCureSkill;           // Parti Cure (Bless of God 671)
    std::function<int64_t(uint32 skillId)> readyAt;   // skill'in yeniden hazır olacağı an (en uzun bekleyen sırası)
    std::function<bool(uint32 npcId)> claimedByOther; // parti dışı bir oyuncu bu yaratığa son 10 sn'de vurdu
    uint8 selfEffects = 0;                             // kendi olumsuz etki bitleri
    std::function<uint32(uint8 effects)> cureSkill;   // bu etkileri kaldıran kullanılabilir cure skill'i (0: yok)
};

class Assistant
{
public:
    void Configure(AssistantProfile profile);
    const AssistantProfile& Profile() const { return m_profile; }
    // İki ayrı anahtar (eski web): Aktif / Pasif = profil enabled (iksir, kendine / parti skill'i, iyileştirme, cure,
    // dinlenme, lider takibi, loot); Bot Başlat / Durdur = Running (yalnız saldırı: hedef, yaklaşma, skill, farm alanı)
    bool Running() const { return m_running; }
    bool Active() const { return m_profile.enabled; }
    bool Working() const { return m_running || m_profile.enabled; }
    const Position& Center() const { return m_center; }
    // Farm alanı içinde mi (dikdörtgen ya da merkez + yarıçap; yasak bölgeler hariç)
    bool InFarmArea(const Position& pos) const;
    void Start(const Position& here);
    void Stop();
    // Bölge değişimi, oyundan çıkış: çalışma zamanı sıfırlanır, profil korunur
    void ResetRuntime();

    AssistantIntent Decide(const AssistantContext& context);
    // Uygulanan niyetin sonucu (başarısızsa hedef değiştirmek için)
    void OnIntentResult(const AssistantIntent& intent, bool ok, int64_t now);
    void OnTargetLost(uint32 targetId, int64_t now);
    // Yaratık öldü (doğuş ölçümü ve debuff temizliği)
    void OnActorDied(uint32 npcId, int64_t now);
    // WIZ_MAGIC_PROCESS geri bildirimi (buff/debuff onayı, resist retry, fail erteleme, heal/cure kilit açma)
    void OnMagicEvent(const MagicEvent& e, uint32 selfId, bool isKo1298, int64_t now);
    // Parti üyesi HP/durum güncellemesi (heal/cure kilit açma, ölümde buff silme)
    void OnPartyHpUpdate(uint32 memberId, int hp, int64_t now);
    void OnPartyStatusClear(uint32 memberId);
    // Bir hedefle uğraşıyor (KS modunda loot bunu beklemez)
    bool Engaged() const { return m_running && m_engaged; }

    const std::string& Status() const { return m_status; }
    nlohmann::json ToJson() const;

private:
    bool Allowed(const NpcActor& npc) const;
    // Avlanma alanında, yasak bölge dışında ve (KS koruması açıksa) başkasının yaratığı değil
    // checkClaim: KS koruması (yalnız yeni hedef seçerken; savaşılan hedef bırakılmaz)
    bool InHuntArea(const NpcActor& npc, const AssistantContext& context, float slack = 0, bool checkClaim = true) const;
    bool PvpZoneActive(const AssistantContext& context) const;
    bool IsHostileUser(const UserActor& user, const AssistantContext& context, float slack = 0) const;
    int32 PickEnemyPlayer(const AssistantContext& context, float* outDist = nullptr) const;
    bool SkillPaused(uint32 skillId, int64_t now) const;
    float Distance(const Position& a, const Position& b) const;
    uint32 PickPotion(const CharacterState& self, int consumableType, uint32 preferred, const AssistantContext& context) const;
    int32 PickTarget(const AssistantContext& context) const;
    uint32 NextSkill(const AssistantContext& context);
    // Ölüm, iksir, dinlenme dışındaki karar (buff, parti, hedef, saldırı); Decide boştayken oturmayı bunun üstüne kurar
    AssistantIntent DecideActive(const AssistantContext& context);
    // Oturan karakter için "yapılacak iş var mı" denemesi: zaman damgaları geri alınır
    AssistantIntent Probe(const AssistantContext& context);
    // Doğuş ölçümü (spawnAoe): farm alanındaki yaratıkların ölüm -> yeniden doğuş süreleri
    void ObserveSpawns(const AssistantContext& context);
    // Dinamik küme merkezi (aoeMode == "cluster"): en yoğun yaratık kümesinin ağırlık merkezi
    std::optional<Position> ComputeClusterAoe(const SkillRow& skill, const AssistantContext& context) const;
    // Saldırı skill'lerinin en uzun menzili (sabit nokta skill'leri hariç; 0: silah menzili)
    float AttackReach(const AssistantContext& context) const;
    bool SkillTimeOk(int64_t now) const;

    struct SpawnRow
    {
        bool alive = true;
        int64_t deathAt = 0, seenAt = 0;
        Position pos;
        std::deque<int64_t> respawns;   // ms
        std::deque<Position> births;
        int attempts = 0;
        bool reserved = false;
    };
    std::unordered_map<uint32, SpawnRow> m_spawns;
    int64_t m_kiteAt = 0, m_kiteStopAt = 0;
    bool m_engaged = false;
    // Takılma önleme: yaklaşmada ilerleme yoksa / HP yanıtı gelmezse hedef bırakılır
    float m_approachLastDist = 0;
    int m_approachStuck = 0;
    int32 m_hpWaitTarget = -1;
    int64_t m_hpWaitSince = 0;
    int m_hpRetries = 0;
    bool Ignored(uint32 id, int64_t now) const;

    AssistantProfile m_profile;
    bool m_running = false;
    std::string m_status = "kapalı";
    Position m_center;
    int64_t m_deadSince = 0;
    bool m_returnAfterRespawn = false;
    size_t m_roundRobin = 0;
    uint32 m_lastAtkSkillId = 0;
    int64_t m_lastSkillAt = 0;
    int64_t m_potionAt[2] = {0, 0};  // HP, MP
    int32 m_approachTarget = -1;
    Position m_approachPos;
    std::unordered_map<uint32, int64_t> m_ignored; // ulaşılamayan / başarısız hedef -> ne zamana kadar atlanır
    std::unordered_map<uint32, int64_t> m_skillPause; // başarısız skill -> ne zamana kadar denenmez
    int32 m_failTarget = -1;   // art arda başarısız olunan hedef
    int m_failCount = 0;
    int64_t m_failSince = 0;
    int64_t m_minorAt = 0;
    std::map<std::pair<uint32, uint32>, int64_t> m_partyBuffUntil; // (skill, üye) -> sürenin dolacağı an
    std::unordered_map<uint32, int64_t> m_partyHealLock;           // üye -> sunucu HP/0x31 yanıtına kadar kilit (max 800ms)
    std::unordered_map<uint32, int64_t> m_partyCureLock;           // üye -> cure kilidi (max 3500ms)
    std::unordered_map<uint32, std::unordered_map<uint32, int64_t>> m_mobDebuffUntil; // mobId -> (debuffSkill -> bitiş)
    double m_spreadAngle = 0;
    float m_spreadRadius = 3.2f;
    int64_t m_spreadNextAt = 0;
    bool m_spreadInit = false;
    std::unordered_map<uint32, int64_t> m_selfSkillAt;           // süreli kendine skill -> son atış
    int64_t m_lastBasicAt = 0;
    std::string m_sitReason;      // rest | idle (asistanın oturttuğu); boşsa oturma kullanıcının
    int64_t m_idleSince = 0;
    bool m_deathChatPending = false;
    int64_t m_deathChatWaitUntil = 0;
};
