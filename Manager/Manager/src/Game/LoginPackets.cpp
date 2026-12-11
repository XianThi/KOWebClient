#include "Game/LoginPackets.h"
#include "Net/Cryption.h"

#include <windows.h>

std::string Cp1254ToUtf8(const std::string& raw)
{
    if (raw.empty())
        return {};
    const int wideCount = MultiByteToWideChar(1254, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wideCount <= 0)
        return raw;
    std::wstring wide(static_cast<size_t>(wideCount), L'\0');
    MultiByteToWideChar(1254, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), wideCount);
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideCount, nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return raw;
    std::string text(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideCount, text.data(), size, nullptr, nullptr);
    return text;
}

std::optional<std::string> Utf8ToCp1254(const std::string& text)
{
    if (text.empty())
        return std::string();
    const int wideCount = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (wideCount <= 0)
        return std::nullopt;
    std::wstring wide(static_cast<size_t>(wideCount), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), wideCount);
    BOOL lossy = FALSE;
    const int size = WideCharToMultiByte(1254, WC_NO_BEST_FIT_CHARS, wide.data(), wideCount, nullptr, 0, nullptr, &lossy);
    if (size <= 0 || lossy)
        return std::nullopt;
    std::string raw(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(1254, WC_NO_BEST_FIT_CHARS, wide.data(), wideCount, raw.data(), size, nullptr, nullptr);
    return raw;
}

static std::string Trim(const std::string& s)
{
    const auto a = s.find_first_not_of(" \t\r\n");
    const auto b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Okuma taştıysa veya bayt kaldıysa paket bu düzende değildir.
static void RequireConsumed(const ByteBuffer& buffer, const char* what)
{
    if (buffer.ReadOverflow())
        throw ProtocolError(std::string(what) + ": paket eksik");
    if (buffer.remaining() != 0)
        throw ProtocolError(std::string(what) + ": paketin sonunda fazla bayt var");
}

// F5 kaydı (exe VA 007C4110). Güncel sunucular aile/kanal adını iki ayrı string olarak gönderir.
static std::vector<ServerEntry> ParseServerListLayout(const Packet& packet, bool separateNames)
{
    Packet r(packet);
    r.rpos(0);
    r.DByte();

    int16 header = 0;
    uint8 count = 0;
    r >> header >> count;

    std::vector<ServerEntry> result;
    for (size_t i = 0; i < count && !r.ReadOverflow(); ++i)
    {
        ServerEntry s;
        std::string nameRaw, karusKing, karusNotice, elmoradKing, elmoradNotice;
        s.listStatus = header;
        r >> s.publicIp >> s.privateIp >> nameRaw;
        if (separateNames)
        {
            std::string channel;
            r >> channel;
            nameRaw += "|" + channel;
        }
        r >> s.population >> s.serverId >> s.groupId >> s.playerCap >> s.freePlayerCap;
        r >> s.unknown8[0] >> s.unknown8[1];
        r >> karusKing >> karusNotice >> elmoradKing >> elmoradNotice;

        s.nameRaw = Cp1254ToUtf8(nameRaw);
        const auto separator = s.nameRaw.find('|');
        if (separator != std::string::npos)
            s.namePrefix = s.nameRaw.substr(0, separator);
        s.name = Trim(s.nameRaw.substr(separator == std::string::npos ? 0 : separator + 1));
        s.karusKing = Cp1254ToUtf8(karusKing);
        s.karusNotice = Cp1254ToUtf8(karusNotice);
        s.elmoradKing = Cp1254ToUtf8(elmoradKing);
        s.elmoradNotice = Cp1254ToUtf8(elmoradNotice);
        result.push_back(std::move(s));
    }
    RequireConsumed(r, "sunucu listesi");
    return result;
}

std::vector<ServerEntry> ParseServerList(const Packet& packet)
{
    // İki düzen de paketin tamamını tüketmeli; kısmi kayıt kabul edilmez.
    std::vector<ServerEntry> legacy, split;
    bool legacyValid = false, splitValid = false;
    try { legacy = ParseServerListLayout(packet, false); legacyValid = true; }
    catch (const ProtocolError&) {}
    try { split = ParseServerListLayout(packet, true); splitValid = true; }
    catch (const ProtocolError&) {}

    if (legacyValid && splitValid && !legacy.empty())
        throw ProtocolError("sunucu listesi düzeni belirsiz");
    if (legacyValid)
        return legacy;
    if (splitValid)
        return split;
    throw ProtocolError("sunucu listesi geçersiz veya eksik");
}

std::vector<CharacterSlot> ParseCharacterSlots(const Packet& packet)
{
    // 4 slot, tahmini ad/zone yok (exe VA 007C7090 / 007C73D0)
    Packet r(packet);
    r.rpos(0);
    r.DByte();

    uint8 subOpcode = 0, result = 0;
    r >> subOpcode >> result;
    if (subOpcode != 1 || result != 1)
        return {};

    std::vector<CharacterSlot> slots;
    for (int slot = 0; slot < 4; ++slot)
    {
        CharacterSlot c;
        c.slot = slot;
        r >> c.name >> c.race >> c.classId >> c.level >> c.unknown >> c.face >> c.hair >> c.zone;
        for (auto& e : c.equipment)
            r >> e.itemId >> e.durability;
        for (auto& e : c.extraEquipment)
            r >> e.itemId >> e.durability;
        c.displayName = Cp1254ToUtf8(c.name);
        slots.push_back(std::move(c));
    }
    RequireConsumed(r, "karakter listesi");
    return slots;
}

LobbyAuthReply ReadLobbyAuthReply(const Packet& packet)
{
    if (packet.GetOpcode() != OP_WORLD_LOGIN && packet.GetOpcode() != OP_WORLD_LOGIN_RESUME)
        throw ProtocolError("beklenmeyen lobi giriş opcode'u");

    Packet r(packet);
    r.rpos(0);
    r.DByte();
    LobbyAuthReply reply;
    r >> reply.passwordToken >> reply.status;
    if (r.ReadOverflow() || reply.passwordToken.size() > 1024)
        throw ProtocolError("lobi giriş yanıtı geçersiz");
    if (reply.passwordToken.find('\0') != std::string::npos)
        throw ProtocolError("yenilenen giriş anahtarı geçersiz");
    return reply;
}

// ------------------------------------------------------------------------------------------------

Packet MakeWorldLoginPacket(const std::string& account, const std::string& passwordToken, const std::string& otpAuthorization)
{
    Packet packet(OP_WORLD_LOGIN);
    packet << account << passwordToken;
    if (otpAuthorization.empty())
    {
        for (int i = 0; i < 5; ++i)
            packet << uint8(0);
    }
    else
        packet << uint8(1) << otpAuthorization << uint32(0);
    return packet;
}

Packet MakeOtpPacket(const std::string& account, const std::string& passwordToken, const std::string& code)
{
    Packet packet(OP_OTP);
    packet << account << passwordToken << code;
    return packet;
}

Packet MakeServerListRequestPacket()
{
    Packet packet(OP_SERVER_LIST);
    packet << uint8(0) << uint8(0);
    return packet;
}

Packet MakeVersionCheckPacket()
{
    Packet packet(WIZ_VERSION_CHECK);
    packet << uint8(0xFF) << uint8(0xFF);
    return packet;
}

Packet MakeGameLoginPacket(const std::string& account, const std::string& passwordToken, const std::string& hwid,
    const std::string& otpAuthorization)
{
    static const uint8 kMiddle[] = {0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01};
    Packet packet(WIZ_LOGIN);
    packet << account << passwordToken;
    // OTP onaylıysa ilk 3 bayt (00 0000) yerine [1][onay str16]
    if (otpAuthorization.empty())
        packet.append(kMiddle, sizeof(kMiddle));
    else
    {
        packet << uint8(1) << otpAuthorization;
        packet.append(kMiddle + 3, sizeof(kMiddle) - 3);
    }
    packet << hwid;
    return packet;
}

Packet MakeLoadingLoginPacket()
{
    Packet packet(WIZ_LOADING_LOGIN);
    packet << uint8(1);
    return packet;
}

Packet MakeAllCharInfoRequestPacket()
{
    Packet packet(WIZ_ALLCHAR_INFO_REQ);
    packet << uint8(1);
    return packet;
}

Packet MakeSelectCharacterPacket(const std::string& account, const std::string& characterName, uint16 zone)
{
    Packet packet(WIZ_SEL_CHAR);
    packet << account << characterName << uint8(1) << zone;
    return packet;
}

Packet MakeGameStartPacket(uint8 stage, uint8 tradeState, const std::string& characterName)
{
    Packet packet(WIZ_GAMESTART);
    packet << stage << tradeState;
    packet.SByte(); // isim uzunluğu u8
    packet << characterName;
    packet.DByte();
    return packet;
}

Packet MakeHotkeyRequestPacket()
{
    // CGameProcMain, exe VA 0x7F53F0
    Packet packet(WIZ_SKILLDATA);
    packet << uint8(2);
    return packet;
}

Packet MakeSpeedHackCheckPacket(uint8 kind, double seconds)
{
    Packet packet(WIZ_SPEEDHACK_CHECK);
    packet << kind;
    packet.append<double>(seconds);
    packet << uint8(0);
    return packet;
}

// ------------------------------------------------------------------------------------------------
// KO 1298 / 1299 Klasik Protokol Paketleri (KnightOnline-Godot referansı)
// ------------------------------------------------------------------------------------------------

std::vector<ServerEntry> ParseServerList1298(const Packet& packet)
{
    Packet r(packet);
    r.rpos(0);
    r.DByte();

    uint8 count = 0;
    r >> count;

    std::vector<ServerEntry> result;
    result.reserve(count);
    for (uint8 i = 0; i < count && !r.ReadOverflow(); ++i)
    {
        ServerEntry s;
        std::string ip, nameRaw;
        int16 users = 0;
        r >> ip >> nameRaw >> users;
        s.publicIp = Trim(ip);
        s.nameRaw = Cp1254ToUtf8(nameRaw);
        const auto separator = s.nameRaw.find('|');
        if (separator != std::string::npos)
            s.namePrefix = s.nameRaw.substr(0, separator);
        s.name = Trim(s.nameRaw.substr(separator == std::string::npos ? 0 : separator + 1));
        s.population = users;
        result.push_back(std::move(s));
    }
    RequireConsumed(r, "1298 sunucu listesi");
    return result;
}

LobbyAuthReply ReadLobbyAuthReply1298(const Packet& packet)
{
    if (packet.GetOpcode() != OP_WORLD_LOGIN)
        throw ProtocolError("1298: beklenmeyen lobi giriş opcode'u");
    Packet r(packet);
    r.rpos(0);
    r.DByte();

    LobbyAuthReply reply;
    r >> reply.status;
    if (r.ReadOverflow())
        throw ProtocolError("1298: lobi giriş yanıtı eksik");
    if (reply.status == 5 && r.remaining() > 0)
    {
        int16 port = 0;
        r >> reply.kickIp >> port;
        if (!r.ReadOverflow() && port > 0)
            reply.kickPort = static_cast<uint16>(port);
    }
    return reply;
}

std::vector<CharacterSlot> ParseCharacterSlots1298(const Packet& packet)
{
    Packet r(packet);
    r.rpos(0);
    r.DByte();

    uint8 result = 0;
    r >> result;
    if (r.ReadOverflow() || result != 1)
        return {};

    std::vector<CharacterSlot> slots;
    slots.reserve(3);
    for (int slot = 0; slot < 3; ++slot)
    {
        CharacterSlot c;
        c.slot = slot;
        uint8 hair = 0, zone = 0;
        r >> c.name >> c.race >> c.classId >> c.level >> c.face >> hair >> zone;
        c.hair = hair;
        c.zone = zone;
        for (auto& e : c.equipment)
            r >> e.itemId >> e.durability;
        c.displayName = Cp1254ToUtf8(c.name);
        slots.push_back(std::move(c));
    }
    RequireConsumed(r, "1298 karakter listesi");
    return slots;
}

Packet MakeWorldLoginPacket1298(const std::string& account, const std::string& password)
{
    Packet packet(OP_WORLD_LOGIN);
    packet.DByte();
    packet << account << password;
    return packet;
}

Packet MakeServerListRequestPacket1298()
{
    return Packet(OP_SERVER_LIST);
}

Packet MakeKickoutPacket1298(const std::string& account)
{
    Packet packet(WIZ_KICKOUT);
    packet.DByte();
    packet << account;
    return packet;
}

Packet MakeVersionCheckPacket1298()
{
    return Packet(WIZ_VERSION_CHECK);
}

Packet MakeGameLoginPacket1298(const std::string& account, const std::string& password)
{
    Packet packet(WIZ_LOGIN);
    packet.DByte();
    packet << account << password;
    return packet;
}

Packet MakeAllCharInfoRequestPacket1298()
{
    return Packet(WIZ_ALLCHAR_INFO_REQ);
}

Packet MakeSelectCharacterPacket1298(const std::string& account, const std::string& characterName, uint8 zoneInit, uint8 zoneCur)
{
    Packet packet(WIZ_SEL_CHAR);
    packet.DByte();
    packet << account << characterName << zoneInit << zoneCur;
    return packet;
}

Packet MakeGameStartPacket1298(uint8 stage)
{
    Packet packet(WIZ_GAMESTART);
    packet << stage;
    return packet;
}

Packet MakeSpeedHackCheckPacket1298(bool init, float seconds)
{
    Packet packet(WIZ_SPEEDHACK_CHECK);
    packet << uint8(init ? 1 : 0);
    packet.append<float>(seconds);
    return packet;
}
