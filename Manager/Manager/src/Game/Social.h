#pragma once

#include "Net/Packet.h"

#include <deque>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Sohbet, parti ve istek politikası. Eski CharacterState / PartyState / RequestPolicy / RepeatingChat'ten aktarıldı.
// Oyun metinleri Windows-1254'tür; burada UTF-8 tutulur.
//   RX WIZ_CHAT [kanal u8][ulus u8][gönderen i32][ad string8][mesaj string16] (gönderen >= 0 ise [durum u8])
//   TX WIZ_CHAT [kanal u8][uzunluk i16][metin]  (1 genel, 3 parti, 4 ordu, 5 bağırma, 6 klan; 2 özel: önce WIZ_CHAT_TARGET)
//   TX WIZ_CHAT_TARGET [1][uzunluk i16][ad]  RX [1][sonuç i16] ...  (1: özel mesaj hedefi seçildi)
//   WIZ_PARTY: RX 2 davet [davet eden i32][ad u16+], 3 üye [sonuç i16][id u32][rütbe u8][ad u16+][maxHp i16][hp i16]
//              [seviye u8][sınıf i16][maxMp i16][mp i16][ulus u8][özel u8][grup u32][tür u8][bayrak u8],
//              4 ayrıldı [id u32], 5 dağıldı, 6 HP [id u32][maxHp i16][hp i16][maxMp i16][mp i16]
//              TX 1 kur+davet [ad u16+][0][1][1], 3 davet [ad u16+][0], 2 yanıt [kabul u8]([1][1]), 4 ayrıl/at [id u32], 5 dağıt
//   WIZ_EXCHANGE RX 1 takas isteği [kişi u32]; TX 2 yanıt [kabul u8]
//   WIZ_CHALLENGE (arena) RX 1 davet [ad u8+]; TX 4 reddet
//   WIZ_PARTY RX 9 durum [id u32][tür u8][açık u8], 29 durum listesi [sayı u8] x ([id u32][tür u8])
//     tür 1-6: olumsuz etki (1/2 hastalık, zehir: Type5 1 ile; 3/5 lanet: Type5 2 ile kaldırılır)
//   WIZ_FRIEND_PROCESS RX 1 liste / 2 güncelleme [sayı i16] x ([ad u16+][id i32][bayrak u8: 1 çevrimiçi, 2 partide]),
//     3 ekleme [durum u8]([ad][id][bayrak]), 4 silme [durum u8][ad], 5 çevrimiçi [ad]; TX 2 yenile [sayı i16] x [ad u16+]

struct ChatMessage
{
    uint8 channel = 0;
    uint8 nation = 0; // kanal 34'te renk ulusa göre
    std::string sender;
    std::string text;
    int64_t at = 0; // unix ms
};

struct PartyMember
{
    uint32 id = 0;
    std::string name;
    bool leader = false;
    uint8 level = 0;
    int16 classId = 0;
    int hp = 0, maxHp = 0, mp = 0, maxMp = 0;
    uint8 effects = 0; // olumsuz etki bitleri (tür - 1)
};

struct FriendEntry
{
    std::string name;
    int32 id = -1;
    bool online = false;
    bool inParty = false;
};

// Etki türleri (1-6) bit maskesi: Type5 cure türünün kaldırabileceği etki var mı
inline bool CureNeeded(int cureType, uint8 effects)
{
    return (cureType == 1 && (effects & 0b11)) || (cureType == 2 && (effects & 0b10100));
}

struct RequestPolicy
{
    struct
    {
        bool autoAccept = false;           // listedekilerin davetini kabul et
        std::vector<std::string> allowedNames;
        bool declineOthers = false;
        bool acceptManager = false;        // aynı Manager'daki karakterlerin davetini kabul et
        bool invite = false;               // listedeki oyuncuları partiye davet et (lider ya da partisizken)
        std::vector<std::string> inviteNames;
        bool acceptFriends = false;        // arkadaş listesindekilerin davetini kabul et
        bool inviteFriends = false;        // çevrimiçi arkadaşları partiye davet et
    } party;
    struct
    {
        bool autoDecline = true;           // listede olmayanların takas isteğini reddet
        bool autoAccept = false;
        std::vector<std::string> allowedNames;
    } trade;
    bool blockArena = true;

    static RequestPolicy FromJson(const nlohmann::json& j);
    static bool Listed(const std::vector<std::string>& names, const std::string& name);
};

struct ChatSettings
{
    struct
    {
        bool enabled = false;
        uint8 channel = 1;        // 1, 3, 5, 6
        std::string text;
        int intervalSeconds = 60; // 1..3600
    } repeat;
    // Chat komutları (eski NativeChatCommands): parti sohbetindeki isteklere buff ile yanıt, eksik buff'ı isteme,
    // genel / bağırma kanalındaki katılma metniyle partiye davet
    struct
    {
        bool respondBuff = false, respondAc = false, respondResist = false, respondSwift = false;
        bool requestBuff = false, requestAc = false, requestSwift = false, requestResist = false;
        bool respondCure = false, respondTp = false, respondEscape = false, requestCure = false;
        bool join = false;
        std::string buffText = "+++", acText = "acac", resistText = "resist", swiftText = "sw", joinText = "addme";
        // Virgülle birden çok komut (ilki istekte gönderilir)
        std::string cureText = "cure", tpText = "444,tptp", escapeText = "...";
    } commands;

    static ChatSettings FromJson(const nlohmann::json& j);
    // Mesaj virgülle ayrılmış komutlardan birine eşit mi (büyük/küçük harf ve kenar boşlukları yok sayılır)
    static bool Matches(const std::string& aliases, const std::string& text);
    static std::string First(const std::string& aliases);
};

struct TradeDoneItem
{
    uint8 pos = 0;
    uint32 itemId = 0;
    int16 count = 0;
    int16 durability = 0;
};

// Okunan sosyal olay (karakter politikaya göre yanıtlar)
struct SocialEvent
{
    enum class Kind : uint8_t
    {
        None,
        Chat,
        PartyInvite,
        PartyChanged,
        PartyError,
        TradeRequest,
        TradeAgree,
        TradeAddResult,
        TradeOtherAdd,
        TradeOtherDecide,
        TradeDone,
        TradeCancel,
        TradeBlocked,
        ArenaInvite,
        PrivateTarget
    } kind = Kind::None;
    uint32 actorId = 0;
    std::string name;
    int16 result = 0;
    uint8 channel = 0;
    std::string text;
    uint32 tradeItemId = 0;
    uint32 tradeCount = 0;
    int16 tradeDurability = 0;
    uint32 tradeCoins = 0;
    bool tradeCoinsKnown = false;
    std::vector<TradeDoneItem> tradeItems;
};

class SocialState
{
public:
    static constexpr size_t kChatHistory = 100;

    void SetKo1298(bool enabled) { m_isKo1298 = enabled; }
    bool IsKo1298() const { return m_isKo1298; }

    // WIZ_CHAT, WIZ_CHAT_TARGET, WIZ_PARTY, WIZ_EXCHANGE, WIZ_CHALLENGE. Okunamayan pakette false + error.
    bool Apply(Packet& packet, uint32 selfId, SocialEvent& event, std::string* error);
    void Clear();

    const std::deque<ChatMessage>& Chat() const { return m_chat; }
    const std::vector<PartyMember>& Party() const { return m_party; }
    const std::vector<FriendEntry>& Friends() const { return m_friends; }
    bool IsFriend(const std::string& name) const;
    nlohmann::json FriendsJson() const;
    bool InParty() const { return !m_party.empty(); }
    bool IsLeader(uint32 selfId) const;
    // Davet gönderildiğinde istemci gibi yerel lider satırı (eski ebApp CommitPartyTransmission)
    void EnsureSelfLeader(uint32 selfId);
    // Davet reddedildiğinde yalnız kendimizden oluşan parti bırakılır (bir sonraki davet yeniden kurar)
    void DropSoloParty(uint32 selfId);
    uint64 Revision() const { return m_revision; }
    nlohmann::json PartyJson() const;
    nlohmann::json ChatJson(size_t last) const;

private:
    void AddChat(ChatMessage message);

    std::deque<ChatMessage> m_chat;
    std::vector<PartyMember> m_party;
    std::vector<FriendEntry> m_friends;
    uint64 m_revision = 0;
    bool m_isKo1298 = false;
};

// Metin UTF-8 verilir; 1254'e çevrilemezse std::runtime_error
Packet MakeChatPacket(uint8 channel, const std::string& text);
Packet MakePrivateTargetPacket(const std::string& name);
// Arkadaş ekle (WIZ_FRIEND_PROCESS 3 [ad u16+]); düello daveti (WIZ_CHALLENGE 1 [ad u8+]) — eski PlayerMenu
Packet MakeFriendAddPacket(const std::string& name, bool isKo1298 = false);
Packet MakeChallengePacket(const std::string& name);
// Arkadaşların durumunu yenile (WIZ_FRIEND_PROCESS 2)
Packet MakeFriendRefreshPacket(const std::vector<FriendEntry>& friends, bool isKo1298 = false);
Packet MakePartyInvitePacket(const std::string& name, bool alreadyInParty, bool isKo1298 = false);
Packet MakePartyReplyPacket(bool accept, bool isKo1298 = false);
Packet MakePartyLeavePacket(bool leader, uint32 selfId, bool isKo1298 = false);
Packet MakeTradeRequestPacket(uint32 id, bool isKo1298 = false);
Packet MakeTradeReplyPacket(bool accept);
Packet MakeTradeAddPacket(uint8 invPos, uint32 itemId, uint32 count);
Packet MakeTradeDecidePacket();
Packet MakeTradeCancelPacket();
Packet MakeArenaReplyPacket(bool accept);
