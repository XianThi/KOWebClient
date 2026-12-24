// ============================================================================
//  Sohbet, parti ve istek politikası: gelen davet / takas / arena istekleri politikaya göre yanıtlanır,
//  tekrarlanan mesaj zamanında gönderilir, özel mesaj hedef seçimi onaylandıktan sonra yazılır.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/LoginPackets.h"
#include "Game/PacketReader.h"

#include <cmath>
#include <format>

namespace
{
constexpr int64_t kPmTimeoutMs = 10000;
constexpr int64_t kInviteTimeoutMs = 30000;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

void PlayerCharacter::RecvSocial(Packet& packet)
{
    SocialEvent event;
    std::string error;
    if (!m_social.Apply(packet, m_world.selfId, event, &error))
    {
        if (!error.empty())
            LOG_WARN("[{}] 0x{:02X} sosyal paket okunamadı: {} ({})", GetName(), packet.GetOpcode(), error, packet.ToHex());
        return;
    }
    using Kind = SocialEvent::Kind;
    const int64_t now = SteadyMs();
    if (packet.GetOpcode() == WIZ_PARTY && packet.size() >= 3)
    {
        const uint8 sub = packet.contents()[0];
        if (sub == 0x06 || sub == 0x09)
        {
            const uint32 mid = m_world.isKo1298
                ? uint32(uint16(packet.contents()[1] | (packet.contents()[2] << 8)))
                : (packet.size() >= 5
                    ? uint32(packet.contents()[1] | (packet.contents()[2] << 8) | (packet.contents()[3] << 16) | (packet.contents()[4] << 24))
                    : 0u);
            if (mid)
            {
                for (const auto& m : m_social.Party())
                {
                    if (m.id != mid)
                        continue;
                    if (sub == 0x06)
                        m_assistant.OnPartyHpUpdate(mid, m.hp, now);
                    else if (sub == 0x09 && m.effects == 0)
                        m_assistant.OnPartyStatusClear(mid);
                    break;
                }
            }
        }
    }
    switch (event.kind)
    {
    case Kind::PartyInvite:
    {
        const bool listed = RequestPolicy::Listed(m_requests.party.allowedNames, event.name);
        const bool peer = (m_requests.party.acceptManager && m_isPeer && m_isPeer(event.name))
            || (m_requests.party.acceptFriends && m_social.IsFriend(event.name));
        if ((m_requests.party.autoAccept && listed) || peer)
        {
            SendGame(MakePartyReplyPacket(true, m_world.isKo1298));
            LOG_INFO("[{}] Parti daveti kabul edildi: {}", GetName(), event.name);
        }
        else if (m_requests.party.declineOthers && !listed && !peer)
        {
            SendGame(MakePartyReplyPacket(false, m_world.isKo1298));
            LOG_INFO("[{}] Parti daveti reddedildi: {}", GetName(), event.name);
        }
        else
        {
            m_socialRun.inviterId = event.actorId;
            m_socialRun.inviterName = event.name;
            m_socialRun.inviteUntil = now + kInviteTimeoutMs;
        }
        break;
    }
    case Kind::PartyError:
    {
        m_social.DropSoloParty(m_world.selfId);
        std::string why;
        switch (event.result)
        {
        case -1: why = "oyuncu bulunamadı, meşgul, başka partide ya da daveti reddetti"; break;
        case -2: why = "seviye farkı parti için uygun değil"; break;
        default: why = "sunucu reddetti (kod " + std::to_string(event.result) + ")"; break;
        }
        const std::string who = m_socialRun.invitedName.empty() ? std::string("Parti daveti") : m_socialRun.invitedName + " daveti";
        LOG_WARN("[{}] {} başarısız: {}", GetName(), who, why);
        PartyNotice(who + " başarısız: " + why);
        m_socialRun.invitedName.clear();
        break;
    }
    case Kind::TradeRequest:
    {
        const auto user = m_world.users.find(event.actorId);
        const std::string name = user != m_world.users.end() ? user->second.name : std::string();
        const bool listed = !name.empty() && RequestPolicy::Listed(m_requests.trade.allowedNames, name);
        if (m_requests.trade.autoAccept && listed)
        {
            StopMoving(true, "takas");
            ResetTrade("open");
            m_trade.otherId = event.actorId;
            m_trade.otherName = name;
            m_trade.autoReceiver = true;
            m_trade.deadlineAt = now + 45000;
            SendGame(MakeTradeReplyPacket(true));
            LOG_INFO("[{}] Takas isteği kabul edildi (oto): {}", GetName(), name);
        }
        else if (m_requests.trade.autoDecline && !listed)
        {
            SendGame(MakeTradeReplyPacket(false));
            LOG_INFO("[{}] Takas isteği reddedildi: {}", GetName(), name.empty() ? std::to_string(event.actorId) : name);
        }
        else
        {
            ResetTrade("incoming");
            m_trade.otherId = event.actorId;
            m_trade.otherName = name;
            m_trade.deadlineAt = now + 30000;
            LOG_INFO("[{}] Gelen takas isteği: {} (id={})", GetName(), name.empty() ? "?" : name, event.actorId);
        }
        break;
    }
    case Kind::TradeAgree:
        if (event.result == 1)
        {
            m_trade.phase = "open";
            m_trade.myDecided = false;
            m_trade.otherDecided = false;
            m_trade.deadlineAt = now + 45000;
            LOG_INFO("[{}] Takas penceresi açıldı: {}", GetName(), m_trade.otherName);
        }
        else
        {
            ResetTrade("cancelled", "Karşı taraf takas isteğini reddetti");
        }
        break;
    case Kind::TradeAddResult:
        if (event.result == 0)
        {
            if (m_trade.pendingCoins > 0)
            {
                m_trade.myCoins = m_trade.myCoins > m_trade.pendingCoins ? m_trade.myCoins - m_trade.pendingCoins : 0;
                m_trade.pendingCoins = 0;
            }
            else if (!m_trade.myOffers.empty())
            {
                m_trade.myOffers.pop_back();
            }
            m_trade.lastResult = "Eşya/Noah takasa eklenemedi";
        }
        else
        {
            m_trade.pendingCoins = 0;
        }
        break;
    case Kind::TradeOtherAdd:
        if (event.tradeItemId == 900000000u)
            m_trade.otherCoins += event.tradeCount;
        else
            m_trade.otherOffers.push_back(TradeOffer{0, event.tradeItemId, event.tradeCount, event.tradeDurability});
        break;
    case Kind::TradeOtherDecide:
        m_trade.otherDecided = true;
        if (m_trade.autoReceiver && !m_trade.myDecided && m_trade.phase == "open")
        {
            SendGame(MakeTradeDecidePacket());
            m_trade.myDecided = true;
            m_trade.phase = "decided";
            LOG_INFO("[{}] Takas otomatik onaylandı (alıcı): {}", GetName(), m_trade.otherName);
        }
        break;
    case Kind::TradeDone:
        if (event.result == 1)
        {
            if (event.tradeCoinsKnown)
                m_state.coins = event.tradeCoins;
            for (const auto& off : m_trade.myOffers)
            {
                if (off.slot < CharacterState::InventorySlots)
                {
                    auto& inv = m_state.inventory[off.slot];
                    if (inv.id == off.itemId)
                    {
                        if (off.count >= uint32(std::max<int16>(0, inv.count)))
                            inv = {};
                        else
                            inv.count = int16(inv.count - int16(off.count));
                    }
                }
            }
            for (const auto& rec : event.tradeItems)
            {
                if (rec.pos < CharacterState::InventorySlots)
                {
                    auto& inv = m_state.inventory[rec.pos];
                    inv.id = rec.itemId;
                    inv.count = rec.count;
                    inv.durability = rec.durability;
                }
            }
            {
                std::lock_guard lock(m_infoMutex);
                m_state.Fill(m_info);
            }
            LOG_INFO("[{}] Takas tamamlandı: {}", GetName(), m_trade.otherName);
            ResetTrade("done", "Takas tamamlandı");
        }
        else
        {
            LOG_WARN("[{}] Takas tamamlanamadı (envanter dolu veya ağırlık aşımı)", GetName());
            ResetTrade("failed", "Takas başarısız (envanter/ağırlık)");
        }
        break;
    case Kind::TradeCancel:
        ResetTrade("cancelled", "Karşı taraf takası iptal etti");
        break;
    case Kind::TradeBlocked:
        ResetTrade("failed", "Takas engellendi (kod " + std::to_string(event.result) + ")");
        break;
    case Kind::ArenaInvite:
        if (!m_world.isKo1298 && m_requests.blockArena)
            SendGame(MakeArenaReplyPacket(false));
        break;
    case Kind::PartyChanged:
        if (!m_socialRun.invitedName.empty())
            for (const auto& m : m_social.Party())
                if (m.name == m_socialRun.invitedName)
                {
                    PartyNotice(m.name + " partiye katıldı");
                    m_socialRun.invitedName.clear();
                    break;
                }
        break;
    case Kind::Chat:
        OnChatCommand(event);
        break;
    case Kind::PrivateTarget:
        if (!m_socialRun.pmName.empty())
        {
            if (event.result == 1 && event.name == m_socialRun.pmName)
                SendGame(MakeChatPacket(2, m_socialRun.pmText));
            else
                LOG_WARN("[{}] Özel mesaj gönderilemedi: {} (sonuç {})", GetName(), m_socialRun.pmName, event.result);
            m_socialRun.pmName.clear();
            m_socialRun.pmText.clear();
        }
        break;
    default:
        break;
    }
    ++m_world.revision;
}

void PlayerCharacter::TickSocial(int64_t now)
{
    if (!m_socialRun.pmName.empty() && now > m_socialRun.pmUntil)
    {
        LOG_WARN("[{}] Özel mesaj hedefi yanıt vermedi: {}", GetName(), m_socialRun.pmName);
        m_socialRun.pmName.clear();
        m_socialRun.pmText.clear();
    }
    if (m_socialRun.inviterId && now > m_socialRun.inviteUntil)
        m_socialRun.inviterId = 0;
    if (!m_socialRun.partyNotice.empty() && now > m_socialRun.partyNoticeUntil)
    {
        m_socialRun.partyNotice.clear();
        ++m_world.revision;
    }
    if (m_trade.deadlineAt && now > m_trade.deadlineAt
        && (m_trade.phase == "incoming" || m_trade.phase == "waiting_agree" || m_trade.phase == "open" || m_trade.phase == "decided"))
    {
        if (m_trade.phase == "incoming")
            SendGame(MakeTradeReplyPacket(false));
        else
            SendGame(MakeTradeCancelPacket());
        ResetTrade("cancelled", "Takas zaman aşımına uğradı");
        ++m_world.revision;
    }
    const auto& repeat = m_chatSettings.repeat;
    if (repeat.enabled && !repeat.text.empty() && !m_world.dead && now >= m_socialRun.nextRepeatAt)
    {
        // Kaçırılan aralıklar toplu gönderilmez; bir sonraki gönderim bundan bir aralık sonradır
        const bool due = m_socialRun.nextRepeatAt != 0;
        m_socialRun.nextRepeatAt = now + repeat.intervalSeconds * 1000ll;
        if (due && (repeat.channel != 3 || m_social.InParty()))
        {
            try
            {
                SendGame(MakeChatPacket(repeat.channel, repeat.text));
            }
            catch (const std::exception& ex)
            {
                LOG_WARN("[{}] Tekrarlanan mesaj gönderilemedi: {}", GetName(), ex.what());
            }
        }
    }
    if (m_social.Revision() != m_socialRun.publishedChat)
    {
        m_socialRun.publishedChat = m_social.Revision();
        ++m_world.revision;
    }
}

nlohmann::json PlayerCharacter::SocialJson() const
{
    nlohmann::json invite = nullptr;
    if (m_socialRun.inviterId)
        invite = {{"id", m_socialRun.inviterId}, {"name", m_socialRun.inviterName}};
    nlohmann::json notice = nullptr;
    if (!m_socialRun.partyNotice.empty())
        notice = m_socialRun.partyNotice;
    auto myOffers = nlohmann::json::array();
    for (const auto& o : m_trade.myOffers)
        myOffers.push_back({{"slot", o.slot}, {"itemId", o.itemId}, {"count", o.count}});
    auto otherOffers = nlohmann::json::array();
    for (const auto& o : m_trade.otherOffers)
        otherOffers.push_back({{"itemId", o.itemId}, {"count", o.count}, {"durability", o.durability}});
    nlohmann::json trade = {
        {"phase", m_trade.phase},
        {"otherId", m_trade.otherId},
        {"otherName", m_trade.otherName},
        {"myDecided", m_trade.myDecided},
        {"otherDecided", m_trade.otherDecided},
        {"myCoins", m_trade.myCoins},
        {"otherCoins", m_trade.otherCoins},
        {"myOffers", std::move(myOffers)},
        {"otherOffers", std::move(otherOffers)},
        {"lastResult", m_trade.lastResult},
    };
    return {{"party", m_social.PartyJson()}, {"partyInvite", std::move(invite)}, {"partyNotice", std::move(notice)},
        {"friends", m_social.FriendsJson()}, {"trade", std::move(trade)}};
}

void PlayerCharacter::ResetTrade(const std::string& phase, const std::string& result)
{
    m_trade = {};
    m_trade.phase = phase;
    m_trade.lastResult = result;
}

void PlayerCharacter::PartyNotice(std::string text)
{
    m_socialRun.partyNotice = std::move(text);
    m_socialRun.partyNoticeUntil = SteadyMs() + 20000;
    ++m_world.revision;
}

void PlayerCharacter::SendPartyInvite(const std::string& name)
{
    const bool inParty = m_social.InParty();
    SendGame(MakePartyInvitePacket(name, inParty, m_world.isKo1298));
    // İstemci davet gönderince boş partide kendini lider satırı olarak kurar; sonraki davetler ekleme (3) olur
    if (!inParty)
        m_social.EnsureSelfLeader(m_world.selfId);
    m_socialRun.invitedName = name;
    PartyNotice(name + " partiye davet edildi, yanıt bekleniyor");
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionRequestsConfigure(const nlohmann::json& args)
{
    m_requests = RequestPolicy::FromJson(args.value("policy", nlohmann::json::object()));
    return {{"applied", true}};
}

nlohmann::json PlayerCharacter::ActionChatConfigure(const nlohmann::json& args)
{
    m_chatSettings = ChatSettings::FromJson(args.value("chat", nlohmann::json::object()));
    m_socialRun.nextRepeatAt = 0; // yeni ayar: ilk mesaj bir aralık sonra
    return {{"applied", true}};
}

nlohmann::json PlayerCharacter::ActionChatSend(const nlohmann::json& args)
{
    const uint8 channel = args.value("channel", uint8(1));
    if (channel == 2)
        throw std::runtime_error("Özel mesaj için chat.pm kullanın");
    SendGame(MakeChatPacket(channel, args.value("text", std::string())));
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionChatPm(const nlohmann::json& args)
{
    const std::string name = args.value("name", std::string());
    const std::string text = args.value("text", std::string());
    if (!m_socialRun.pmName.empty())
        throw std::runtime_error("Önceki özel mesaj bekleniyor");
    MakeChatPacket(2, text); // metin yazılabilir mi (hata hemen dönsün)
    SendGame(MakePrivateTargetPacket(name));
    m_socialRun.pmName = name;
    m_socialRun.pmText = text;
    m_socialRun.pmUntil = SteadyMs() + kPmTimeoutMs;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionPartyInvite(const nlohmann::json& args)
{
    const std::string name = args.value("name", std::string());
    if (m_social.InParty() && !m_social.IsLeader(m_world.selfId))
        throw std::runtime_error("Yalnızca parti lideri davet edebilir");
    if (m_social.Party().size() >= 8)
        throw std::runtime_error("Parti dolu");
    SendPartyInvite(name);
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionPartyReply(const nlohmann::json& args)
{
    if (!m_socialRun.inviterId)
        throw std::runtime_error("Bekleyen parti daveti yok");
    const bool accept = args.value("accept", false);
    SendGame(MakePartyReplyPacket(accept, m_world.isKo1298));
    m_socialRun.inviterId = 0;
    ++m_world.revision;
    return {{"accepted", accept}};
}

nlohmann::json PlayerCharacter::ActionTradeRequest(const nlohmann::json& args)
{
    // WIZ_EXCHANGE [1][kişi][1/2]: hedef çevrede ve 5 m içinde olmalı (id veya name ile)
    uint32 id = args.value("id", 0u);
    const std::string nameArg = args.value("name", std::string());
    if (!id && !nameArg.empty())
    {
        for (const auto& [uid, u] : m_world.users)
        {
            if (u.name == nameArg)
            {
                id = uid;
                break;
            }
        }
    }
    const auto user = m_world.users.find(id);
    if (!id || user == m_world.users.end())
        throw std::runtime_error("Oyuncu çevrede değil");
    const float d = float(std::hypot(double(user->second.pos.x) - m_world.pos.x, double(user->second.pos.z) - m_world.pos.z));
    if (d > 5.f)
        throw std::runtime_error(std::format("Takas için en fazla 5 m yakın olun ({:.1f} m)", d));
    ResetTrade("waiting_agree");
    m_trade.otherId = id;
    m_trade.otherName = user->second.name;
    m_trade.deadlineAt = SteadyMs() + 30000;
    SendGame(MakeTradeRequestPacket(id, m_world.isKo1298));
    ++m_world.revision;
    return {{"sent", true}, {"otherId", id}, {"otherName", user->second.name}};
}

nlohmann::json PlayerCharacter::ActionTradeReply(const nlohmann::json& args)
{
    if (m_trade.phase != "incoming")
        throw std::runtime_error("Yanıt bekleyen takas isteği yok");
    const bool accept = args.value("accept", false);
    if (accept)
        StopMoving(true, "takas");
    SendGame(MakeTradeReplyPacket(accept));
    if (accept)
    {
        m_trade.phase = "open";
        m_trade.deadlineAt = SteadyMs() + 45000;
    }
    else
    {
        ResetTrade("cancelled", "Takas isteği reddedildi");
    }
    ++m_world.revision;
    return {{"accepted", accept}};
}

nlohmann::json PlayerCharacter::ActionTradeAdd(const nlohmann::json& args)
{
    if (m_trade.phase != "open")
        throw std::runtime_error("Açık bir takas penceresi yok");
    const uint32 coins = args.value("coins", 0u);
    if (coins > 0)
    {
        if (coins > m_state.coins)
            throw std::runtime_error("Yetersiz Noah");
        m_trade.myCoins += coins;
        m_trade.pendingCoins = coins;
        SendGame(MakeTradeAddPacket(255, 900000000u, coins));
        ++m_world.revision;
        return {{"added", "coins"}, {"coins", coins}};
    }
    int slot = args.value("slot", -1);
    const uint32 wantedId = args.value("itemId", 0u);
    if (slot < 0 && wantedId > 0)
    {
        for (size_t i = 0; i < CharacterState::InventorySlots; ++i)
        {
            if (m_state.inventory[i].id == wantedId)
            {
                slot = int(i);
                break;
            }
        }
    }
    if (slot < 0 || slot >= int(CharacterState::InventorySlots))
        throw std::runtime_error("Geçersiz envanter yuvası veya eşya bulunamadı");
    const auto& inv = m_state.inventory[size_t(slot)];
    if (!inv.id)
        throw std::runtime_error("Seçilen yuva boş");
    const uint32 maxCount = uint32(std::max<int16>(1, inv.count));
    const uint32 count = args.contains("count") && args["count"].is_number()
        ? std::clamp(args.value("count", maxCount), 1u, maxCount)
        : maxCount;
    m_trade.myOffers.push_back(TradeOffer{uint8(slot), inv.id, count, inv.durability});
    SendGame(MakeTradeAddPacket(uint8(slot), inv.id, count));
    ++m_world.revision;
    return {{"added", "item"}, {"slot", slot}, {"itemId", inv.id}, {"count", count}};
}

nlohmann::json PlayerCharacter::ActionTradeDecide(const nlohmann::json&)
{
    if (m_trade.phase != "open")
        throw std::runtime_error("Onaylanacak açık takas yok");
    SendGame(MakeTradeDecidePacket());
    m_trade.myDecided = true;
    m_trade.phase = "decided";
    ++m_world.revision;
    return {{"decided", true}};
}

nlohmann::json PlayerCharacter::ActionTradeCancel(const nlohmann::json&)
{
    if (m_trade.phase == "incoming")
        SendGame(MakeTradeReplyPacket(false));
    else if (m_trade.phase == "waiting_agree" || m_trade.phase == "open" || m_trade.phase == "decided")
        SendGame(MakeTradeCancelPacket());
    ResetTrade("cancelled", "Takas iptal edildi");
    ++m_world.revision;
    return {{"cancelled", true}};
}

nlohmann::json PlayerCharacter::ActionUserInspect(const nlohmann::json& args)
{
    // Oyuncu bilgisi: WIZ_SURROUNDING_USER [2][ad u8+] (istemcideki oyuncu bilgisi penceresi)
    if (m_world.isKo1298)
        throw std::runtime_error("Oyuncu inceleme 1298 sunucularında desteklenmiyor");
    const auto raw = Utf8ToCp1254(args.value("name", std::string()));
    if (!raw || raw->empty() || raw->size() > 20)
        throw std::runtime_error("Geçersiz karakter adı");
    Packet p(WIZ_SURROUNDING_USER);
    p << uint8(2) << uint8(raw->size());
    p.append(reinterpret_cast<const uint8*>(raw->data()), raw->size());
    SendGame(p);
    m_inspect = {{"name", args.value("name", std::string())}, {"pending", true}};
    return {{"pending", true}};
}

void PlayerCharacter::RecvUserInfo(Packet& packet)
{
    // [2][durum u8] 1: [ad u8+][seviye u8][sınıf i16][NP u32][ladder u32][u8][klan u16][işaret u16][klan derecesi u8]
    //   [klan rütbesi u8][klan adı u8+][klan lideri u8+][durum u8][rebirth u8][sıra i16] ...
    PacketReader r(packet);
    try
    {
        if (r.get<uint8>() != 2)
            return;
        const uint8 status = r.get<uint8>();
        if (status != 1)
        {
            m_inspect["pending"] = false;
            m_inspect["error"] = status == 2 || status == 3 ? "Oyuncu bulunamadı" : "İstek reddedildi";
            ++m_world.revision;
            return;
        }
        nlohmann::json d;
        d["name"] = Cp1254ToUtf8(r.string8());
        d["level"] = r.get<uint8>();
        d["classId"] = r.get<int16>();
        d["realmPoints"] = r.get<uint32>();
        d["ladderPoints"] = r.get<uint32>();
        r.get<uint8>();
        d["clanId"] = r.get<uint16>();
        r.get<uint16>();
        d["clanGrade"] = r.get<uint8>();
        d["clanRank"] = r.get<uint8>();
        d["clan"] = Cp1254ToUtf8(r.string8());
        d["clanLeader"] = Cp1254ToUtf8(r.string8());
        r.get<uint8>();
        d["rebirth"] = r.get<uint8>();
        d["rank"] = r.get<int16>();
        d["pending"] = false;
        m_inspect = std::move(d);
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Oyuncu bilgisi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

// Oyuncu menüsü (eski PlayerMenu): hedef çevredeki oyuncu kimliğiyle verilir
namespace
{
const UserActor& MenuTarget(const WorldState& world, const nlohmann::json& args)
{
    const uint32 id = args.value("id", 0u);
    const auto it = world.users.find(id);
    if (!id || it == world.users.end())
        throw std::runtime_error("Oyuncu çevrede değil");
    return it->second;
}
} // namespace

nlohmann::json PlayerCharacter::ActionPartyKick(const nlohmann::json& args)
{
    const uint32 id = args.value("id", 0u);
    if (!m_social.IsLeader(m_world.selfId))
        throw std::runtime_error("Yalnız parti lideri atabilir");
    if (id == m_world.selfId || std::none_of(m_social.Party().begin(), m_social.Party().end(), [&](const PartyMember& m) { return m.id == id; }))
        throw std::runtime_error("Oyuncu partide değil");
    SendGame(MakePartyLeavePacket(false, id, m_world.isKo1298)); // [4][üye u32/u16]
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionFriendAdd(const nlohmann::json& args)
{
    const UserActor& user = MenuTarget(m_world, args);
    if (user.nation != m_state.nation)
        throw std::runtime_error("Arkadaşlık aynı ulustan olmalı");
    if (m_social.IsFriend(user.name))
        throw std::runtime_error("Zaten arkadaş");
    SendGame(MakeFriendAddPacket(user.name, m_world.isKo1298));
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionArenaRequest(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("1v1 Arena düello 1298 sunucularında desteklenmiyor");
    const UserActor& user = MenuTarget(m_world, args);
    if (m_social.InParty())
        throw std::runtime_error("Partideyken düello daveti gönderilemez");
    SendGame(MakeChallengePacket(user.name));
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionPartyLeave(const nlohmann::json&)
{
    if (!m_social.InParty())
        throw std::runtime_error("Partide değil");
    SendGame(MakePartyLeavePacket(m_social.IsLeader(m_world.selfId), m_world.selfId, m_world.isKo1298));
    return {{"sent", true}};
}
