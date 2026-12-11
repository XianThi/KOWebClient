#pragma once

#include "Net/Packet.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

// Lobi (F2/F3/F5/FD) ve oyun girişi (2B/01/0C/04/0D) paketleri (ManagerApp LoginPackets/Proto'dan aktarıldı).
// Okuyucular paketin tamamını tüketmezse ProtocolError fırlatır; tahmini ofset kullanılmaz.

// OP_SERVER_LIST (F5) kaydı. Metinler UTF-8'e çevrilmiş halde tutulur (sunucu Windows-1254 gönderir).
struct ServerEntry
{
    std::string publicIp;
    std::string privateIp;
    std::string name;        // kanal adı ("Aile|Kanal" ise '|' sonrası)
    std::string namePrefix;  // aile adı ('|' öncesi), yoksa boş
    std::string nameRaw;     // birleşik ad
    int16 listStatus = 0;    // liste başlığındaki durum alanı
    // Açık kaynak LoginServer::UpdateServerList'te bu dört alan sServerID, sGroupID, sPlayerCap, sFreePlayerCap'tir;
    // canlı sunucuda kapasite olduğu doğrulanmadı (nüfus "kapasiteyi" aşabiliyor). ManagerApp yalnızca nüfusu kullanır.
    int16 population = 0;    // anlık oyuncu (CCU); 10000 veya negatif: kapalı
    uint16 serverId = 0;
    uint16 groupId = 0;
    uint16 playerCap = 0;
    uint16 freePlayerCap = 0;
    uint8 unknown8[2]{};
    std::string karusKing, karusNotice, elmoradKing, elmoradNotice;

    bool IsAvailable() const { return population >= 0 && population != 10000; }
};

struct CharacterEquipment
{
    uint32 itemId = 0;
    int16 durability = 0;
};

// WIZ_ALLCHAR_INFO_REQ yanıtındaki 4 slottan biri. Boş slotun adı boştur.
struct CharacterSlot
{
    int slot = 0;
    std::string name;        // sunucudaki ham bayt dizisi (WIZ_SEL_CHAR'a aynen gönderilir)
    std::string displayName; // UTF-8
    uint8 race = 0;
    int16 classId = 0;
    uint8 level = 0;
    uint8 unknown = 0;
    uint8 face = 0;
    uint32 hair = 0;
    int16 zone = 0;
    std::array<CharacterEquipment, 8> equipment{};
    std::array<CharacterEquipment, 9> extraEquipment{};
};

// OP_WORLD_LOGIN (F3) / F4 yanıtı: [u16 len][yenilenmiş pw-token][durum u8]. 1 = başarılı, 5 = hesap başka yerde açık.
struct LobbyAuthReply
{
    uint8 status = 0;
    std::string passwordToken;
    // 1298 AUTH_IN_GAME (5) yanıtında gelen eski oturum adresi
    std::string kickIp;
    uint16 kickPort = 0;
};

// Windows-1254 -> UTF-8 (oyun metinleri). Geçersiz girdide ham metni döndürür.
std::string Cp1254ToUtf8(const std::string& raw);
// UTF-8 -> Windows-1254 (oyuna giden metinler). 1254'te karşılığı olmayan karakterde nullopt.
std::optional<std::string> Utf8ToCp1254(const std::string& text);

std::vector<ServerEntry> ParseServerList(const Packet& packet);
std::vector<ServerEntry> ParseServerList1298(const Packet& packet);
std::vector<CharacterSlot> ParseCharacterSlots(const Packet& packet);      // USKO: 4 slot
std::vector<CharacterSlot> ParseCharacterSlots1298(const Packet& packet);  // 1298: 3 slot
LobbyAuthReply ReadLobbyAuthReply(const Packet& packet);
LobbyAuthReply ReadLobbyAuthReply1298(const Packet& packet);

// ---- Lobi
// otpAuthorization: OTP onaylandıysa [1][onay str16][u32 0], değilse 5 x 0
Packet MakeWorldLoginPacket(const std::string& account, const std::string& passwordToken, const std::string& otpAuthorization = {});
Packet MakeWorldLoginPacket1298(const std::string& account, const std::string& password);
// OP_OTP: [hesap str16][token str16][kod str16]
Packet MakeOtpPacket(const std::string& account, const std::string& passwordToken, const std::string& code);
Packet MakeServerListRequestPacket();
Packet MakeServerListRequestPacket1298();
Packet MakeKickoutPacket1298(const std::string& account);

// ---- Oyun girişi
Packet MakeVersionCheckPacket();
Packet MakeVersionCheckPacket1298();
Packet MakeGameLoginPacket(const std::string& account, const std::string& passwordToken, const std::string& hwid,
    const std::string& otpAuthorization = {});
Packet MakeGameLoginPacket1298(const std::string& account, const std::string& password);
Packet MakeLoadingLoginPacket();
Packet MakeAllCharInfoRequestPacket();
Packet MakeAllCharInfoRequestPacket1298();
Packet MakeSelectCharacterPacket(const std::string& account, const std::string& characterName, uint16 zone);
Packet MakeSelectCharacterPacket1298(const std::string& account, const std::string& characterName, uint8 zoneInit, uint8 zoneCur);
Packet MakeGameStartPacket(uint8 stage, uint8 tradeState, const std::string& characterName);
Packet MakeGameStartPacket1298(uint8 stage);
Packet MakeHotkeyRequestPacket();
// Kalp atışı: kind 0 = kısa aralık, 1 = uzun aralık; seconds = istemci açılışından beri geçen süre
Packet MakeSpeedHackCheckPacket(uint8 kind, double seconds);
Packet MakeSpeedHackCheckPacket1298(bool init, float seconds);
