#pragma once

// ============================================================================
//  İlerleme: görevler, başarımlar / unvanlar, dönüşüm ve klan simgeleri.
//  Paketler eski ManagerApp'ten (WorldInteraction.cpp readQuests, NativeAchievements.cpp, NativeTitles.cpp,
//  NativeTransformation.cpp, NativeClanSymbols.cpp) doğrulanmıştır; tüm alanlar little-endian.
//
//  WIZ_QUEST 0x64 (RX)
//    1  [i16 n] n x [u16 görev][u8 durum]      giriş listesi (liste yenilenir)
//    2  [u16 görev][u8 durum]                  tek görev durumu (0 sıfırlandı, 1 etkin, 2 bitti, 3 teslime hazır)
//    9/1 [u16 görev][4 x i16]                  öldürme sayaçları;  9/2 [u16 görev][u8 1..4][i16]  tek sayaç
//    9/3 [u8 kip][i16 n] n x [u16 görev][4 x i16]  toplu sayaçlar
//    7  [u32 konuşma][u16 NPC SSID]             NPC görev teklifleri (uygunluk Quest_Helper'dan)
//    8  [u16 yıl][u8 ay][u8 gün][u8 saat][u8 dk][u8 sn]   takvim
//    10 8 x ([u32 eşya][u32 adet]) (5. yuvada eşya 0 ise adet okunmadan biter)   ödül özeti
//    11 [u32 Quest_Npc_Desc_us]                 yaratık / NPC bilgisi
//    13 [u8 durum]                             hata (metin 7431 + durum)
//    3/4/5/6/12/14 RX: istemci yok sayar (gövde okunmaz)
//  WIZ_QUEST (TX) Quest_Helper satır kimliği (u32) taşır, görev kimliği değil:
//    3 kendiliğinden görev bildirimi (giriş / seviye / EXP), 4 teslim (sayaç ya da envanter tamamlanınca kendiliğinden),
//    5 bırak, 6 ayrıntı, 7 NPC teklifinden seçim, 14 [i16 n][u32 x n] 9/3 kip 2 toplu yanıtı
//  WIZ_NPC_EVENT 0x20 (TX) [1][npc u32][FFFFFFFF]  NPC ile konuş
//  WIZ_SELECT_MSG 0x55 (RX) [u32 NPC SSID][u8 tür][u32 menü bağlamı][u32 konuşma][menü i32 x n][ayrılmış u32 x m][u8 n][bağlam]
//    tür 2/3/25: 12 menü; 19: 10 menü + 2; 20: 8 menü + 4; 1/6/8 (tohum) ve 4/5 (görev penceresi): 2 + 10
//    (TX) [u8 seçim][u8 n][bağlam aynen] (+ 4/5 penceresinde [u8 ek seçim]: 255 yok, 55/5 ödül seçimi)
//
//  WIZ_USER_ACHIEVE 0x99
//    TX 3 [u16 n<=32] n x [u16 başarım]  ilerleme isteği      RX 3 [i16 n] n x [u16][u8 durum][u16][u16]
//    TX 4 (gövdesiz) özet                                     RX 4 [5 x u32][3 x u16 son][5 x u16 kategori]
//    TX 2 [u16] ödül al (durum 4)                             RX 2 [u16][i16 sonuç]   RX 1 [u16][u8 durum] tamamlandı
//    TX 6 / 7 [u16] süreli başarımı başlat / iptal            RX 6 / 7 [u16][i16 sonuç]   RX 5 / 8 [u16] süre bitti
//    TX 16 / 17 [u16 başarım][u16 unvan] kapak / yetenek unvanı   RX 16 / 17 [u16][u16 unvan][i16 sonuç](-5: [i16 sn])
//    TX 18 / 19 (gövdesiz) unvanı kaldır                          RX 18 / 19 [i16 sonuç](-1: [i16 sn])
//    Durum: 4 ödül alınabilir, 4'ten büyük tamamlandı.
//
//  WIZ_KNIGHTS_PROCESS 0x3C alt 0x23: klan simgesi
//    TX [u8 0x23][i16 klan]   RX [u8 0x23][u16 durum] durum != 0: [u16][i16 klan][i16 sürüm][i16 uzunluk][bayt]
//    İçerik istemcinin doku dosyasıdır (NTF / TGA); Manager çözmez, Web PNG'ye çevirir.
//
//  Dönüşüm: DisguiseRing_us satırının skill'i (6. tür) kendine sıradan WIZ_MAGIC_PROCESS ile kullanılır.
// ============================================================================

#include "Net/Packet.h"

#include <nlohmann/json.hpp>
#include <vector>

#include <array>
#include <deque>
#include <map>
#include <set>
#include <string>

struct QuestObjective
{
    uint8 kind = 0;          // 1 yaratık (sayaç), 2 eşya (envanter)
    uint32 id = 0;           // eşya kimliği (yaratıkta ilk SSID)
    int64_t current = 0;
    int64_t required = 0;
};

struct QuestProgress
{
    uint8 status = 0;
    std::array<int16, 4> counters{};
    bool countersKnown = false;
    std::vector<QuestObjective> objectives;
    bool complete = false;
};

// Sunucuya gönderilecek kendiliğinden görev yanıtı (64/3, 64/4)
struct QuestReply
{
    uint8 subtype = 0;
    uint16 questId = 0;
    uint32 helper = 0;
    uint64 seq = 0;
};

// NPC / görev penceresi (0x55 ya da 64/7)
struct QuestDialog
{
    struct Option
    {
        uint32 index = 0, rawSlot = 0;
        int32 id = 0;           // menü kimliği (55/2'de görev kimliği)
        uint16 questId = 0;
        int status = -1;
        uint32 helper = 0;
        int32 guideId = -1;
    };
    bool open = false;
    bool pending = false;
    std::string kind;            // questList | npc | seed | questViewer
    uint8 subtype = 0;
    uint32 npcId = 0, npcSsid = 0, talkId = 0, menuContext = 0;
    std::vector<Option> options;
    std::vector<uint8> context;
    uint16 questId = 0;
    int viewerStatus = -1;
    uint32 viewerHelper = 0;
    std::string operation;       // accept | turn-in | inspect | script-action
    bool automaticNotification = false;
    bool narrativeOnly = false;
    bool replyExtraChoice = false;
    bool requiresRange = true;
    bool rewardMetadata = false;
    bool rewardChoiceRequired = false;
    bool bonusChoiceRequired = false;
    uint32 exchangeId = 0, exchangeType = 0;
    nlohmann::json requirements = nlohmann::json::array(), rewards = nlohmann::json::array(),
                   bonusRewards = nlohmann::json::array(), pages = nlohmann::json::array();
    uint64 seq = 0;
};

// NPC ile konuşmanın bağı: açılıştaki görev durumları ve seçilen görev (doğrudan gelen teslim penceresini doğrulamak için)
struct TalkBinding
{
    uint32 npcId = 0, ssid = 0;
    bool active = false;
    std::map<uint16, std::pair<uint8, uint32>> opening; // görev -> (durum, helper)
    uint16 selQuest = 0;
    int selStatus = -1;
    uint32 selHelper = 0;
    std::string action;
    uint64 seq = 0;
    bool continuation = false;
    uint16 contQuest = 0;
    int contStatus = -1;
    uint32 contHelper = 0;
};

struct AchievementProgress
{
    uint8 status = 0;
    uint16 counter0 = 0;
    uint16 counter1 = 0;
};

struct ClanMark
{
    int16 version = 0;
    std::string data; // ham doku dosyası
};

struct ProgressBoard
{
    std::map<uint16, QuestProgress> quests;
    bool questsKnown = false;
    std::string questResult;
    uint64 questResultSeq = 0;
    std::map<uint16, std::array<int16, 4>> counterRecords; // 64/9 sayaçları (ayrı ömürlü, eklenir)
    std::deque<QuestReply> replies;
    uint64 replySeq = 0;
    struct Completion
    {
        std::string state;      // queued | sent | confirmed | cancelled
        uint8 questStatus = 0;
        uint64 seq = 0;
    };
    std::map<uint16, Completion> completions;
    std::set<uint32> sentAutomatic;
    std::vector<uint16> completionQueue;   // 9/3 tamamlananlar (kip 2'de 64/14 ile yanıtlanır)
    bool progressReplyPending = false;
    int64_t replyRetryAt = 0;
    std::deque<std::pair<uint16, uint32>> notifications; // gönderilen yanıtın (görev, NPC SSID) bağlamı
    bool completionDirty = false;
    nlohmann::json clock;                  // 64/8
    nlohmann::json itemSummary;            // 64/10
    nlohmann::json monsterInfo;            // 64/11
    QuestDialog dialog;
    TalkBinding talk;
    uint64 dialogSeq = 0;

    std::map<uint16, AchievementProgress> achievements;
    std::deque<uint16> achievementQueue; // ilerlemesi istenecek başarımlar (32'lik paketler)
    bool achievementsRequested = false;
    int64_t lastAchievementBatch = 0;
    std::array<uint32, 5> summaryCounters{};
    std::array<uint16, 3> recentAchievements{};
    std::array<uint16, 5> categoryCounts{};
    bool summaryKnown = false;
    std::string achievementResult;
    std::string titleResult;

    std::map<int16, ClanMark> clanMarks;
    std::map<int32, int> markAttempts; // (klan << 16 | sürüm) -> deneme
    int16 markInFlight = 0;
    int16 markInFlightVersion = 0;
    int64_t markSentAt = 0;

    uint32 autoTransform = 0; // DisguiseRing kaydı (0 kapalı)
    int64_t transformTriedAt = 0;
    int transformFailures = 0;
    std::string transformResult;
};
