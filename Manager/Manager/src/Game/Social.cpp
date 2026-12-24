#include "Game/Social.h"
#include "Game/LoginPackets.h"
#include "Game/PacketReader.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <stdexcept>

namespace
{
int64_t UnixMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Parti paketindeki adlar u16 uzunlukludur
std::string Text16(PacketReader& r)
{
    const uint16 n = r.get<uint16>();
    return Cp1254ToUtf8(r.string(n));
}

std::string Raw(const std::string& utf8, size_t maxBytes, const char* what)
{
    auto raw = Utf8ToCp1254(utf8);
    if (!raw)
        throw std::runtime_error(std::string(what) + " oyun karakter kümesinde (1254) yazılamıyor");
    if (raw->empty() || raw->size() > maxBytes || raw->find('\0') != std::string::npos)
        throw std::runtime_error(std::string(what) + " boş veya çok uzun");
    return *raw;
}

std::vector<std::string> Names(const nlohmann::json& j)
{
    std::vector<std::string> out;
    if (!j.is_array())
        return out;
    for (const auto& v : j)
        if (v.is_string() && !v.get<std::string>().empty() && v.get<std::string>().size() <= 64)
            out.push_back(v.get<std::string>());
    if (out.size() > 1000)
        throw std::runtime_error("İsim listesi en fazla 1000 kayıt");
    return out;
}
} // namespace

RequestPolicy RequestPolicy::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        throw std::runtime_error("İstek politikası nesne olmalı");
    RequestPolicy p;
    const auto party = j.value("party", nlohmann::json::object());
    p.party.autoAccept = party.value("autoAccept", false);
    p.party.allowedNames = Names(party.value("allowedNames", nlohmann::json::array()));
    p.party.declineOthers = party.value("declineOthers", false);
    p.party.acceptManager = party.value("acceptManager", false);
    p.party.invite = party.value("invite", false);
    p.party.inviteNames = Names(party.value("inviteNames", nlohmann::json::array()));
    p.party.acceptFriends = party.value("acceptFriends", false);
    p.party.inviteFriends = party.value("inviteFriends", false);
    const auto trade = j.value("trade", nlohmann::json::object());
    p.trade.autoDecline = trade.value("autoDecline", true);
    p.trade.autoAccept = trade.value("autoAccept", false);
    p.trade.allowedNames = Names(trade.value("allowedNames", nlohmann::json::array()));
    p.blockArena = j.value("arena", nlohmann::json::object()).value("block", true);
    return p;
}

bool RequestPolicy::Listed(const std::vector<std::string>& names, const std::string& name)
{
    auto norm = [](const std::string& v) {
        size_t a = 0, b = v.size();
        while (a < b && std::isspace(static_cast<unsigned char>(v[a]))) ++a;
        while (b > a && std::isspace(static_cast<unsigned char>(v[b - 1]))) --b;
        std::string out;
        out.reserve(b - a);
        for (size_t i = a; i < b; ++i)
            out.push_back(char(std::tolower(static_cast<unsigned char>(v[i]))));
        return out;
    };
    const std::string target = norm(name);
    if (target.empty())
        return false;
    for (const auto& n : names)
        if (norm(n) == target)
            return true;
    return false;
}

ChatSettings ChatSettings::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        throw std::runtime_error("Sohbet ayarları nesne olmalı");
    ChatSettings s;
    const auto r = j.value("repeat", nlohmann::json::object());
    s.repeat.enabled = r.value("enabled", false);
    s.repeat.channel = r.value("channel", uint8(1));
    s.repeat.text = r.value("text", std::string());
    s.repeat.intervalSeconds = std::clamp(r.value("intervalSeconds", 60), 1, 3600);
    if (s.repeat.channel != 1 && s.repeat.channel != 3 && s.repeat.channel != 5 && s.repeat.channel != 6)
        throw std::runtime_error("Tekrar kanalı 1, 3, 5 veya 6 olmalı");
    if (s.repeat.enabled)
        Raw(s.repeat.text, 512, "Tekrarlanan mesaj"); // yazılabilir mi
    const auto c = j.value("commands", nlohmann::json::object());
    auto& k = s.commands;
    k.respondBuff = c.value("respondBuff", false);
    k.respondAc = c.value("respondAc", false);
    k.respondResist = c.value("respondResist", false);
    k.respondSwift = c.value("respondSwift", false);
    k.requestBuff = c.value("requestBuff", false);
    k.requestAc = c.value("requestAc", false);
    k.requestSwift = c.value("requestSwift", false);
    k.requestResist = c.value("requestResist", false);
    k.respondCure = c.value("respondCure", false);
    k.respondTp = c.value("respondTp", false);
    k.respondEscape = c.value("respondEscape", false);
    k.requestCure = c.value("requestCure", false);
    k.join = c.value("join", false);
    for (auto [key, field] : {std::pair{"buffText", &k.buffText}, {"acText", &k.acText}, {"resistText", &k.resistText},
             {"swiftText", &k.swiftText}, {"joinText", &k.joinText}, {"cureText", &k.cureText}, {"tpText", &k.tpText},
             {"escapeText", &k.escapeText}})
    {
        std::string value = c.value(key, *field);
        if (value.empty() || value.size() > 64 || First(value).empty() || value.find_first_of("\r\n") != std::string::npos)
            throw std::runtime_error(std::string("Komut metni 1-64 karakter, tek satır olmalı: ") + key);
        *field = value;
    }
    return s;
}

namespace
{
std::string Trim(std::string text)
{
    const auto a = text.find_first_not_of(" \t");
    const auto b = text.find_last_not_of(" \t");
    text = a == std::string::npos ? std::string() : text.substr(a, b - a + 1);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}
} // namespace

bool ChatSettings::Matches(const std::string& aliases, const std::string& text)
{
    const std::string wanted = Trim(text);
    if (wanted.empty())
        return false;
    size_t start = 0;
    for (;;)
    {
        const size_t end = aliases.find(',', start);
        if (Trim(aliases.substr(start, end == std::string::npos ? std::string::npos : end - start)) == wanted)
            return true;
        if (end == std::string::npos)
            return false;
        start = end + 1;
    }
}

std::string ChatSettings::First(const std::string& aliases)
{
    const auto a = aliases.substr(0, aliases.find(','));
    const auto b = a.find_first_not_of(" \t");
    return b == std::string::npos ? std::string() : a.substr(b, a.find_last_not_of(" \t") - b + 1);
}

bool SocialState::IsFriend(const std::string& name) const
{
    return std::any_of(m_friends.begin(), m_friends.end(), [&](const FriendEntry& f) { return f.name == name; });
}

nlohmann::json SocialState::FriendsJson() const
{
    auto list = nlohmann::json::array();
    for (const auto& f : m_friends)
        list.push_back({{"name", f.name}, {"online", f.online}, {"inParty", f.inParty}});
    return list;
}

void SocialState::EnsureSelfLeader(uint32 selfId)
{
    if (!m_party.empty() || !selfId)
        return;
    m_party = {PartyMember{selfId, {}, true}};
    ++m_revision;
}

void SocialState::DropSoloParty(uint32 selfId)
{
    if (m_party.size() == 1 && m_party.front().id == selfId)
    {
        m_party.clear();
        ++m_revision;
    }
}

void SocialState::Clear()
{
    m_party.clear();
    m_friends.clear();
    ++m_revision;
}

void SocialState::AddChat(ChatMessage message)
{
    m_chat.push_back(std::move(message));
    while (m_chat.size() > kChatHistory)
        m_chat.pop_front();
    ++m_revision;
}

bool SocialState::IsLeader(uint32 selfId) const
{
    return std::any_of(m_party.begin(), m_party.end(), [&](const PartyMember& m) { return m.id == selfId && m.leader; });
}

bool SocialState::Apply(Packet& packet, uint32 selfId, SocialEvent& event, std::string* error)
{
    PacketReader r(packet);
    using Kind = SocialEvent::Kind;
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_CHAT:
        {
            const uint8 channel = r.get<uint8>();
            if (m_isKo1298)
            {
                // 1298: başlık/sürekli duyuru alt kanallarını atla; diğerlerinde i16 gönderen
                if (channel == 0 || channel == 9 || channel == 10 || channel == 11 || channel == 12)
                    return false;
                const uint8 nation = r.get<uint8>();
                const int32 sender = int32(r.get<int16>());
                ChatMessage m;
                m.channel = channel;
                m.nation = nation;
                m.sender = Cp1254ToUtf8(r.string8());
                m.text = Cp1254ToUtf8(r.string16());
                m.at = UnixMs();
                event = {Kind::Chat, uint32(std::max(0, sender)), m.sender, 0, channel, m.text};
                AddChat(std::move(m));
                return true;
            }
            // Bilgi / duyuru kanallarının farklı düzenleri vardır; yalnızca normal sohbet zarfı okunur
            static const uint8 skipped[] = {0, 9, 10, 11, 21, 25, 26, 27, 28, 30, 32, 33, 37, 38, 39, 40, 41};
            if (std::find(std::begin(skipped), std::end(skipped), channel) != std::end(skipped))
                return false;
            const uint8 nation = r.get<uint8>();
            const int32 sender = r.get<int32>();
            ChatMessage m;
            m.channel = channel;
            m.nation = nation;
            m.sender = Cp1254ToUtf8(r.string8());
            m.text = Cp1254ToUtf8(r.string16());
            m.at = UnixMs();
            event = {Kind::Chat, uint32(std::max(0, sender)), m.sender, 0, channel, m.text};
            AddChat(std::move(m));
            return true;
        }
        case WIZ_CHAT_TARGET:
        {
            if (m_isKo1298)
            {
                const uint8 result = r.get<uint8>();
                if (result == 3) // CHAT_TARGET_BLOCK_STATE
                    return false;
                event.kind = Kind::PrivateTarget;
                event.result = int16(result);
                if (r.remaining() >= 2)
                    event.name = Cp1254ToUtf8(r.string16());
                return true;
            }
            const uint8 mode = r.get<uint8>();
            if (mode != 1)
                return false;
            event.kind = Kind::PrivateTarget;
            event.result = r.get<int16>();
            if (event.result == 1)
                event.name = Cp1254ToUtf8(r.string16());
            return true;
        }
        case WIZ_PARTY:
        {
            const uint8 sub = r.get<uint8>();
            auto readId = [&]() -> uint32 { return m_isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>(); };
            auto readSignedId = [&]() -> int32 { return m_isKo1298 ? int32(r.get<int16>()) : r.get<int32>(); };
            switch (sub)
            {
            case 1: // parti kuruldu: kendisi lider
                m_party = {PartyMember{selfId, {}, true}};
                break;
            case 2:
            {
                const int32 inviter = readSignedId();
                if (inviter < 0)
                {
                    event.kind = Kind::PartyError; // davet sonucu (hata kodu)
                    event.result = int16(inviter);
                    return true;
                }
                event = {Kind::PartyInvite, uint32(inviter), Text16(r)};
                return true;
            }
            case 3:
            {
                if (m_isKo1298)
                {
                    const int16 id = r.get<int16>();
                    if (id < 0)
                    {
                        event.kind = Kind::PartyError;
                        event.result = id;
                        return true;
                    }
                    PartyMember m;
                    m.id = uint32(uint16(id));
                    const uint8 leaderFlag = r.get<uint8>();
                    m.name = Text16(r);
                    m.maxHp = r.get<int16>();
                    m.hp = r.get<int16>();
                    m.level = r.get<uint8>();
                    m.classId = r.get<int16>();
                    m.maxMp = r.get<int16>();
                    m.mp = r.get<int16>();
                    if (!r.empty())
                        r.get<uint8>(); // ulus
                    auto it = std::find_if(m_party.begin(), m_party.end(), [&](const PartyMember& p) { return p.id == m.id; });
                    if (leaderFlag == 100)
                    {
                        for (auto& p : m_party)
                            p.leader = false;
                        m.leader = true;
                    }
                    else if (it != m_party.end())
                    {
                        m.leader = it->leader;
                    }
                    else
                    {
                        // 1298/1299: SP_PARTY_INSERT 100 bayrağı göndermez; partide henüz lider yoksa ilk gelen üye (index 0) liderdir
                        const bool hasLeader = std::any_of(m_party.begin(), m_party.end(), [](const PartyMember& p) { return p.leader; });
                        m.leader = !hasLeader;
                    }
                    if (it != m_party.end())
                        *it = m;
                    else if (m_party.size() < 8)
                        m_party.push_back(m);
                    break;
                }
                const int16 result = r.get<int16>();
                if (result != 1)
                {
                    event.kind = Kind::PartyError; // davet sunucu tarafından reddedildi
                    event.result = result;
                    return true;
                }
                PartyMember m;
                m.id = r.get<uint32>();
                m.leader = r.get<uint8>() == 100;
                m.name = Text16(r);
                m.maxHp = r.get<int16>();
                m.hp = r.get<int16>();
                m.level = r.get<uint8>();
                m.classId = r.get<int16>();
                m.maxMp = r.get<int16>();
                m.mp = r.get<int16>();
                auto it = std::find_if(m_party.begin(), m_party.end(), [&](const PartyMember& p) { return p.id == m.id; });
                if (it != m_party.end())
                    *it = m;
                else if (m_party.size() < 8)
                    m_party.push_back(m);
                break;
            }
            case 4:
            {
                const uint32 id = readId();
                if (id == selfId)
                    m_party.clear();
                else
                {
                    std::erase_if(m_party, [&](const PartyMember& p) { return p.id == id; });
                    if (m_isKo1298 && !m_party.empty()
                        && std::none_of(m_party.begin(), m_party.end(), [](const PartyMember& p) { return p.leader; }))
                        m_party.front().leader = true;
                }
                break;
            }
            case 5:
                m_party.clear();
                break;
            case 6:
            {
                const uint32 id = readId();
                for (auto& p : m_party)
                    if (p.id == id)
                    {
                        p.maxHp = r.get<int16>();
                        p.hp = r.get<int16>();
                        p.maxMp = r.get<int16>();
                        p.mp = r.get<int16>();
                    }
                break;
            }
            case 9:
            {
                const uint32 id = readId();
                const uint8 type = r.get<uint8>();
                const bool on = r.get<uint8>() != 0;
                if (type < 1 || type > 6)
                    return false;
                for (auto& p : m_party)
                    if (p.id == id)
                        p.effects = on ? uint8(p.effects | (1 << (type - 1))) : uint8(p.effects & ~(1 << (type - 1)));
                break;
            }
            case 28:
            {
                if (!m_isKo1298)
                    return false;
                const int16 leader = r.get<int16>();
                if (leader < 0)
                    return false;
                for (auto& p : m_party)
                    p.leader = p.id == uint32(uint16(leader));
                break;
            }
            case 29:
            {
                const uint8 count = r.get<uint8>();
                for (uint8 n = 0; n < count; ++n)
                {
                    const uint32 id = readId();
                    const uint8 type = r.get<uint8>();
                    if (type >= 1 && type <= 6)
                        for (auto& p : m_party)
                            if (p.id == id)
                                p.effects = uint8(p.effects | (1 << (type - 1)));
                }
                break;
            }
            case 30:
            {
                if (m_isKo1298)
                    return false; // 1298: SP_PARTY_BLOCK_SET
                const int32 leader = r.get<int32>();
                if (leader < 0)
                    return false;
                for (auto& p : m_party)
                    p.leader = p.id == uint32(leader);
                break;
            }
            default:
                return false;
            }
            ++m_revision;
            event.kind = Kind::PartyChanged;
            return true;
        }
        case WIZ_FRIEND_PROCESS:
        {
            const uint8 sub = r.get<uint8>();
            if (m_isKo1298)
            {
                auto upsert1298 = [&](const std::string& name, uint8 flags) {
                    if (name.empty())
                        return;
                    FriendEntry f;
                    f.name = name;
                    f.online = (flags & 1) != 0;
                    f.inParty = (flags & 2) != 0;
                    auto it = std::find_if(m_friends.begin(), m_friends.end(), [&](const FriendEntry& e) { return e.name == f.name; });
                    if (it != m_friends.end())
                        *it = std::move(f);
                    else if (m_friends.size() < 512)
                        m_friends.push_back(std::move(f));
                };
                if (sub == 1)
                {
                    m_friends.clear();
                    const uint8 count = r.get<uint8>();
                    for (uint8 n = 0; n < count; ++n)
                    {
                        const std::string name = Cp1254ToUtf8(r.string8());
                        const uint8 flags = r.get<uint8>();
                        upsert1298(name, flags);
                    }
                }
                else if (sub == 2)
                {
                    const uint8 result = r.get<uint8>();
                    const std::string name = Cp1254ToUtf8(r.string8());
                    if (result != 0)
                        return false;
                    const uint8 flags = r.empty() ? 0 : r.get<uint8>();
                    upsert1298(name, flags);
                }
                else if (sub == 3)
                {
                    const uint8 result = r.get<uint8>();
                    const std::string name = Cp1254ToUtf8(r.string8());
                    if (result != 0 && result != 2)
                        return false;
                    std::erase_if(m_friends, [&](const FriendEntry& f) { return f.name == name; });
                }
                else
                    return false;
                ++m_revision;
                return true;
            }
            auto upsert = [&](FriendEntry f) {
                auto it = std::find_if(m_friends.begin(), m_friends.end(), [&](const FriendEntry& e) { return e.name == f.name; });
                if (it != m_friends.end())
                    *it = std::move(f);
                else if (m_friends.size() < 512)
                    m_friends.push_back(std::move(f));
            };
            auto entry = [&]() {
                FriendEntry f;
                f.name = Text16(r);
                f.id = r.get<int32>();
                const uint8 flags = r.get<uint8>();
                f.online = (flags & 1) != 0;
                f.inParty = (flags & 2) != 0;
                return f;
            };
            if (sub == 1 || sub == 2)
            {
                const int16 count = r.get<int16>();
                if (count < 0 || count > 512)
                    return false;
                if (sub == 1)
                    m_friends.clear();
                for (int16 n = 0; n < count; ++n)
                    upsert(entry());
            }
            else if (sub == 3)
            {
                if (r.get<uint8>() != 0)
                    return false;
                upsert(entry());
            }
            else if (sub == 4)
            {
                if (r.get<uint8>() != 0)
                    return false;
                const std::string name = Text16(r);
                std::erase_if(m_friends, [&](const FriendEntry& f) { return f.name == name; });
            }
            else if (sub == 5)
            {
                const std::string name = Text16(r);
                for (auto& f : m_friends)
                    if (f.name == name)
                        f.online = true;
            }
            else
                return false;
            ++m_revision;
            return true;
        }
        case WIZ_EXCHANGE:
        {
            const uint8 sub = r.get<uint8>();
            switch (sub)
            {
            case 1: // SP_TRADE_REQ
                event.kind = Kind::TradeRequest;
                event.actorId = m_isKo1298 ? uint32(r.get<uint16>()) : r.get<uint32>();
                return true;
            case 2: // SP_TRADE_AGREE
                event.kind = Kind::TradeAgree;
                event.result = int16(r.get<uint8>());
                return true;
            case 3: // SP_TRADE_ADD sonuc
                event.kind = Kind::TradeAddResult;
                event.result = int16(r.get<uint8>());
                return true;
            case 4: // SP_TRADE_OTHER_ADD
                event.kind = Kind::TradeOtherAdd;
                event.tradeItemId = r.get<uint32>();
                event.tradeCount = r.get<uint32>();
                event.tradeDurability = r.remaining() >= 2 ? r.get<int16>() : int16(0);
                return true;
            case 6: // SP_TRADE_OTHER_DECIDE
                event.kind = Kind::TradeOtherDecide;
                return true;
            case 7: // SP_TRADE_DONE
            {
                event.kind = Kind::TradeDone;
                event.result = int16(r.get<uint8>());
                if (event.result == 1 && r.remaining() >= 4)
                {
                    event.tradeCoins = r.get<uint32>();
                    event.tradeCoinsKnown = true;
                    if (r.remaining() >= 2)
                    {
                        const int16 count = r.get<int16>();
                        if (count > 0 && count <= 28)
                        {
                            for (int16 i = 0; i < count && r.remaining() >= 9; ++i)
                            {
                                TradeDoneItem it;
                                it.pos = r.get<uint8>();
                                it.itemId = r.get<uint32>();
                                it.count = r.get<int16>();
                                it.durability = r.get<int16>();
                                event.tradeItems.push_back(it);
                            }
                        }
                    }
                }
                return true;
            }
            case 8: // SP_TRADE_CANCEL
                event.kind = Kind::TradeCancel;
                return true;
            case 10: // SP_TRADE_BLOCKED (1298)
                event.kind = Kind::TradeBlocked;
                event.actorId = m_isKo1298 && r.remaining() >= 2 ? uint32(r.get<uint16>()) : (r.remaining() >= 4 ? r.get<uint32>() : 0u);
                event.result = r.empty() ? int16(0) : int16(r.get<uint8>());
                return true;
            default:
                return false;
            }
        }
        case WIZ_CHALLENGE:
            if (r.get<uint8>() != 1)
                return false;
            event = {Kind::ArenaInvite, 0, Cp1254ToUtf8(r.string8())};
            return true;
        default:
            return false;
        }
    }
    catch (const std::exception& ex)
    {
        if (error)
            *error = ex.what();
        return false;
    }
}

nlohmann::json SocialState::PartyJson() const
{
    auto list = nlohmann::json::array();
    for (const auto& p : m_party)
        list.push_back({{"id", p.id}, {"name", p.name}, {"leader", p.leader}, {"level", p.level}, {"classId", p.classId},
            {"hp", p.hp}, {"maxHp", p.maxHp}, {"mp", p.mp}, {"maxMp", p.maxMp}, {"effects", p.effects}});
    return list;
}

nlohmann::json SocialState::ChatJson(size_t last) const
{
    auto list = nlohmann::json::array();
    const size_t from = m_chat.size() > last ? m_chat.size() - last : 0;
    for (size_t i = from; i < m_chat.size(); ++i)
        list.push_back({{"channel", m_chat[i].channel}, {"nation", m_chat[i].nation}, {"sender", m_chat[i].sender}, {"text", m_chat[i].text}, {"at", m_chat[i].at}});
    return list;
}

Packet MakeChatPacket(uint8 channel, const std::string& text)
{
    if (channel < 1 || channel > 6)
        throw std::runtime_error("Sohbet kanalı 1-6 olmalı");
    const std::string raw = Raw(text, 512, "Mesaj");
    Packet p(WIZ_CHAT);
    p << channel << int16(raw.size());
    p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    return p;
}

Packet MakePrivateTargetPacket(const std::string& name)
{
    const std::string raw = Raw(name, 32, "Karakter adı");
    Packet p(WIZ_CHAT_TARGET);
    p << uint8(1) << int16(raw.size());
    p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    return p;
}

Packet MakeFriendAddPacket(const std::string& name, bool isKo1298)
{
    const std::string raw = Raw(name, 20, "Karakter adı");
    Packet p(WIZ_FRIEND_PROCESS);
    if (isKo1298)
    {
        p << uint8(2) << uint8(raw.size());
        p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
        return p;
    }
    p << uint8(3) << uint16(raw.size());
    p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    return p;
}

Packet MakeChallengePacket(const std::string& name)
{
    const std::string raw = Raw(name, 20, "Karakter adı");
    Packet p(WIZ_CHALLENGE);
    p << uint8(1) << uint8(raw.size());
    p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    return p;
}

Packet MakeFriendRefreshPacket(const std::vector<FriendEntry>& friends, bool isKo1298)
{
    Packet p(WIZ_FRIEND_PROCESS);
    if (isKo1298)
    {
        p << uint8(1);
        return p;
    }
    std::vector<std::string> names;
    for (const auto& f : friends)
        if (auto raw = Utf8ToCp1254(f.name); raw && !raw->empty() && raw->size() <= 20)
            names.push_back(*raw);
    p << uint8(2) << int16(names.size());
    for (const auto& raw : names)
    {
        p << uint16(raw.size());
        p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    }
    return p;
}

Packet MakePartyInvitePacket(const std::string& name, bool alreadyInParty, bool isKo1298)
{
    const std::string raw = Raw(name, 20, "Karakter adı");
    Packet p(WIZ_PARTY);
    p << uint8(alreadyInParty ? 3 : 1) << uint16(raw.size());
    p.append(reinterpret_cast<const uint8*>(raw.data()), raw.size());
    if (!isKo1298)
    {
        p << uint8(0);
        if (!alreadyInParty)
            p << uint8(1) << uint8(1); // parti çubuğu ve savaş tablosu görünümü
    }
    return p;
}

Packet MakePartyReplyPacket(bool accept, bool isKo1298)
{
    Packet p(WIZ_PARTY);
    p << uint8(2) << uint8(accept ? 1 : 0);
    if (!isKo1298 && accept)
        p << uint8(1) << uint8(1);
    return p;
}

Packet MakePartyLeavePacket(bool leader, uint32 selfId, bool isKo1298)
{
    Packet p(WIZ_PARTY);
    if (leader)
        p << uint8(5);
    else if (isKo1298)
        p << uint8(4) << uint16(selfId);
    else
        p << uint8(4) << selfId;
    return p;
}

Packet MakeTradeRequestPacket(uint32 id, bool isKo1298)
{
    Packet p(WIZ_EXCHANGE);
    if (isKo1298)
        p << uint8(1) << int16(id) << uint8(1);
    else
        p << uint8(1) << id << uint8(2);
    return p;
}

Packet MakeTradeReplyPacket(bool accept)
{
    Packet p(WIZ_EXCHANGE);
    p << uint8(2) << uint8(accept ? 1 : 0);
    return p;
}

Packet MakeTradeAddPacket(uint8 invPos, uint32 itemId, uint32 count)
{
    Packet p(WIZ_EXCHANGE);
    p << uint8(3) << invPos << itemId << count;
    return p;
}

Packet MakeTradeDecidePacket()
{
    Packet p(WIZ_EXCHANGE);
    p << uint8(5);
    return p;
}

Packet MakeTradeCancelPacket()
{
    Packet p(WIZ_EXCHANGE);
    p << uint8(8);
    return p;
}

Packet MakeArenaReplyPacket(bool accept)
{
    Packet p(WIZ_CHALLENGE);
    p << uint8(accept ? 3 : 4);
    return p;
}
