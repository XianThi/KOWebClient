// ============================================================================
//  Faz 7 ekleri: chat komutları (parti buff istekleri / yanıtları, "addme" ile davet), stat ve skill puanı
//  dağıtma, oturum sayaçları (EXP, Noah, NP, öldürme), Genie (sunucu tarafı av) ve madencilik / balıkçılık.
//  Paket düzenleri eski ManagerApp NativeChatCommands / NativeGenie / NativeMining / SessionMetrics'ten.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/PacketReader.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace
{
constexpr int64_t kRequestExpireMs = 15000;
constexpr int64_t kAskIntervalMs = 30000;
// Genie şarj eşyaları (öncelik sırasıyla)
constexpr uint32 kGenieChargeItems[] = {900772000, 810305000, 810306000, 810378000, 811062000};

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string Lower(std::string text)
{
    const auto a = text.find_first_not_of(" \t");
    const auto b = text.find_last_not_of(" \t");
    text = a == std::string::npos ? std::string() : text.substr(a, b - a + 1);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

bool HoldsTool(const CharacterState& s, int kind)
{
    for (size_t hand : {size_t(6), size_t(8)})
        if (const ItemSlot& item = s.equipment[hand]; item.id && item.durability > 0)
            if (const ItemBasicRow* basic = GameData::Get(s.isKo1298).FindItemBasic(item.id); basic && basic->kind == kind)
                return true;
    return false;
}
} // namespace

// ------------------------------------------------------------------------------------------------
// Chat komutları
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::OnChatCommand(const SocialEvent& event)
{
    const auto& k = m_chatSettings.commands;
    const std::string text = Lower(event.text);
    if (event.actorId == m_world.selfId || text.empty())
        return;
    const int64_t now = SteadyMs();
    // Parti sohbetinde, parti üyesinden buff / cure / TP / escape isteği
    if (event.channel == 3)
    {
        const bool member = std::any_of(m_social.Party().begin(), m_social.Party().end(),
            [&](const PartyMember& m) { return m.id == event.actorId; });
        if (!member)
            return;
        if (event.text.rfind("@KO", 0) == 0 && OnPartyLootChat(event.actorId, event.text))
            return;
        int category = 0;
        if (k.respondBuff && ChatSettings::Matches(k.buffText, event.text))
            category = 1;
        else if (k.respondAc && ChatSettings::Matches(k.acText, event.text))
            category = 2;
        else if (k.respondSwift && ChatSettings::Matches(k.swiftText, event.text))
            category = 6;
        else if (k.respondResist && ChatSettings::Matches(k.resistText, event.text))
            category = 8;
        else if (k.respondCure && ChatSettings::Matches(k.cureText, event.text))
            category = 101;
        else if (k.respondTp && ChatSettings::Matches(k.tpText, event.text))
            category = 102;
        else if (k.respondEscape && ChatSettings::Matches(k.escapeText, event.text))
            category = 103;
        if (!category)
            return;
        // Aynı üyenin aynı isteği kuyrukta tekrarlanmaz (süresi uzatılır)
        for (auto& q : m_extras.buffRequests)
            if (q.category == category && q.memberId == event.actorId)
            {
                q.expiresAt = now + kRequestExpireMs;
                return;
            }
        if (m_extras.buffRequests.size() < 32)
            m_extras.buffRequests.push_back({category, event.actorId, now + kRequestExpireMs});
        return;
    }
    // Genel / bağırma kanalında katılma metni: aynı ulustan yakındaki oyuncu partiye davet edilir
    if (k.join && (event.channel == 1 || event.channel == 5) && ChatSettings::Matches(k.joinText, event.text))
    {
        const auto user = m_world.users.find(event.actorId);
        if (user == m_world.users.end() || user->second.nation != m_state.nation)
            return;
        if ((m_social.InParty() && !m_social.IsLeader(m_world.selfId)) || m_social.Party().size() >= 8)
            return;
        try
        {
            SendPartyInvite(user->second.name);
            LOG_INFO("[{}] Katılma isteği: {} partiye davet edildi", GetName(), user->second.name);
        }
        catch (const std::exception& ex)
        {
            LOG_WARN("[{}] Davet gönderilemedi: {}", GetName(), ex.what());
        }
    }
}

void PlayerCharacter::TrainingClock(int64_t now)
{
    const bool running = m_state.loaded && m_state.hp > 0 && m_state.level >= 10 && m_combat.sitting && !m_world.dead;
    if (running == m_extras.trainingRunning)
        return;
    // Oturma başladı / bitti: süre, tur ve EXP sıfırlanır
    m_extras.trainingRunning = running;
    m_extras.trainingSince = now;
    m_extras.trainingElapsedMs = 0;
    m_extras.trainingCount = 0;
    m_extras.trainingExp = 0;
    ++m_world.revision;
}

void PlayerCharacter::TickExtras(int64_t now)
{
    if (!m_extras.startedAt)
        m_extras.startedAt = now;
    TrainingClock(now);

    // Buff isteklerine yanıt: kategoriye uyan, kullanılabilir en yüksek seviyeli 4. tür skill
    while (!m_extras.buffRequests.empty() && m_extras.buffRequests.front().expiresAt < now)
        m_extras.buffRequests.pop_front();
    if (!m_extras.buffRequests.empty() && !m_combat.castingSkill && !m_world.dead && !IsMoving())
    {
        const auto request = m_extras.buffRequests.front();
        m_extras.buffRequests.pop_front();
        uint32 best = 0;
        int bestLevel = -1;
        const PartyMember* asker = nullptr;
        for (const auto& m : m_social.Party())
            if (m.id == request.memberId)
                asker = &m;
        int32 castTarget = int32(request.memberId);
        if (request.category == 101)
            best = asker && asker->hp > 0 ? CureSkillFor(asker->effects, now) : 0; // etkisi bilinmeyene atılmaz
        else if (request.category == 102 || request.category == 103)
        {
            // TP: Summon Friend (Type8 12, parti üyesine); escape: Escape (Type8 1, kendi çevresi)
            const int warp = request.category == 102 ? 12 : 1;
            for (const auto& [id, skill] : GameData::Get(m_world.isKo1298).skills)
                if (id / 1000 == uint32(m_state.classId) && skill.warpType == warp
                    && (warp == 12 ? skill.target == 4 : skill.target == 6) && SkillReady(id, now))
                {
                    best = id;
                    break;
                }
            if (request.category == 103)
                castTarget = int32(m_world.selfId);
            if (!asker || asker->hp <= 0)
                best = 0;
        }
        for (const auto& [id, skill] : GameData::Get(m_world.isKo1298).skills)
        {
            if (request.category > 100)
                break;
            if (id / 1000 != uint32(m_state.classId) || !skill.HasType(4) || skill.buffType != request.category)
                continue;
            const auto rule = ClassifySkillTarget(skill.target);
            if (rule != SkillTargetRule::Friendly && rule != SkillTargetRule::Party)
                continue;
            if (SkillReady(id, now) && skill.needLevel > bestLevel)
            {
                best = id;
                bestLevel = skill.needLevel;
            }
        }
        if (best)
        {
            const std::string error = CastSkill(best, castTarget);
            if (!error.empty())
                LOG_DEBUG("[{}] Buff isteği yanıtlanamadı: {}", GetName(), error);
        }
    }

    // Eksik buff'ı partiden iste (en fazla 30 sn'de bir)
    const auto& k = m_chatSettings.commands;
    if (m_social.InParty() && !m_world.dead)
    {
        const struct
        {
            bool enabled;
            int category;
            const std::string& text;
        } asks[5] = {{k.requestBuff, 1, k.buffText}, {k.requestAc, 2, k.acText}, {k.requestSwift, 6, k.swiftText},
            {k.requestResist, 8, k.resistText}, {k.requestCure, 0, k.cureText}};
        const bool sick = (SelfEffects() & 0b10111) != 0; // hastalık / zehir / lanet
        for (int i = 0; i < 5; ++i)
            if (asks[i].enabled && (asks[i].category ? !m_world.buffs.contains(uint8(asks[i].category)) : sick)
                && now - m_extras.lastRequestAt[i] >= kAskIntervalMs)
            {
                m_extras.lastRequestAt[i] = now;
                try
                {
                    SendGame(MakeChatPacket(3, ChatSettings::First(asks[i].text)));
                }
                catch (const std::exception&)
                {
                }
                break;
            }
    }

    // Listedeki oyuncuları partiye davet (lider ya da partisizken, 8'den az üye, aynı ulus, görünürse; ad başına 30 sn)
    const auto& rp = m_requests.party;
    if (rp.inviteFriends && !m_social.Friends().empty() && now >= m_extras.nextFriendRefreshAt)
    {
        m_extras.nextFriendRefreshAt = now + 30000;
        try
        {
            SendGame(MakeFriendRefreshPacket(m_social.Friends(), m_world.isKo1298));
        }
        catch (const std::exception&)
        {
        }
    }
    if ((rp.invite || rp.inviteFriends) && now >= m_extras.nextInviteAt && !m_world.dead
        && (!m_social.InParty() || m_social.IsLeader(m_world.selfId)) && m_social.Party().size() < 8)
    {
        m_extras.nextInviteAt = now + 2000;
        // Aday adlar: listedeki görünen aynı ulustan oyuncular ve çevrimiçi, partide olmayan arkadaşlar
        std::vector<std::string> names;
        if (rp.invite)
            for (const auto& [id, user] : m_world.users)
                if (user.nation == m_state.nation && RequestPolicy::Listed(rp.inviteNames, user.name))
                    names.push_back(user.name);
        if (rp.inviteFriends)
            for (const auto& f : m_social.Friends())
                if (f.online && !f.inParty)
                    names.push_back(f.name);
        for (const auto& name : names)
        {
            if (std::any_of(m_social.Party().begin(), m_social.Party().end(), [&](const PartyMember& m) { return m.name == name; }))
                continue;
            auto& last = m_extras.invitedAt[Lower(name)];
            if (last && now - last < 30000)
                continue;
            last = now;
            try
            {
                SendPartyInvite(name);
                LOG_INFO("[{}] Partiye davet edildi: {}", GetName(), name);
            }
            catch (const std::exception& ex)
            {
                LOG_WARN("[{}] Davet gönderilemedi: {}", GetName(), ex.what());
            }
            break;
        }
    }

    // Madencilik / balıkçılık denemesi
    if (!m_world.isKo1298 && m_extras.miningActive && now >= m_extras.nextAttemptAt && !m_world.dead)
    {
        m_extras.nextAttemptAt = now + m_extras.attemptIntervalMs;
        Packet p(WIZ_MINING);
        p << uint8(m_extras.miningMode == 1 ? 2 : 7);
        SendGame(p);
    }
}

void PlayerCharacter::CountProgress(uint64 expBefore, uint8 levelBefore, uint64 maxExpBefore, uint32 coinsBefore)
{
    // EXP: aynı seviyede artış; bir seviye atlandıysa eski seviyenin kalanı + yeni EXP
    uint64 exp = 0;
    if (m_state.level == levelBefore && m_state.experience > expBefore)
        exp = m_state.experience - expBefore;
    else if (m_state.level == levelBefore + 1)
        exp = (maxExpBefore > expBefore ? maxExpBefore - expBefore : 0) + m_state.experience;
    m_extras.expGained += exp;
    if (exp)
        PushScene("exp", int32(m_world.selfId), 0, int64_t(exp));
    if (m_state.level > levelBefore)
        PushScene("level", int32(m_world.selfId), 0, m_state.level);
    if (m_state.coins > coinsBefore)
    {
        m_extras.coinsGained += m_state.coins - coinsBefore;
        PushScene("coins", int32(m_world.selfId), 0, int64_t(m_state.coins) - coinsBefore);
    }
}

void PlayerCharacter::PushScene(const char* kind, int32 actor, uint32 id, int64_t amount)
{
    m_scene.push_back({++m_sceneSeq, kind, actor, id, amount});
    while (m_scene.size() > 48)
        m_scene.pop_front();
}

std::unordered_map<uint32, int64_t> PlayerCharacter::InventoryTotals() const
{
    std::unordered_map<uint32, int64_t> totals;
    for (const auto& item : m_state.inventory)
        if (item.id)
            totals[item.id] += std::max<int64_t>(1, item.count);
    return totals;
}

void PlayerCharacter::PushItemGains(const std::unordered_map<uint32, int64_t>& before)
{
    for (const auto& [id, count] : InventoryTotals())
    {
        const auto it = before.find(id);
        const int64_t gained = count - (it != before.end() ? it->second : 0);
        if (gained > 0)
            PushScene("item", int32(m_world.selfId), id, gained);
    }
}

nlohmann::json PlayerCharacter::SceneJson() const
{
    // [[sıra, tür, aktör, kimlik, miktar], ...]
    auto events = nlohmann::json::array();
    for (const auto& e : m_scene)
        events.push_back({e.seq, e.kind, e.actor, e.id, e.amount});
    return {{"scene", {{"seq", m_sceneSeq}, {"events", std::move(events)}}}};
}

void PlayerCharacter::RecvExtras(Packet& packet)
{
    PacketReader r(packet);
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_LOYALTY_CHANGE:
        {
            const uint8 mode = r.get<uint8>();
            if (mode != 1 && mode != 3)
                return;
            const uint32 loyalty = r.get<uint32>();
            if (m_extras.loyaltyKnown && loyalty > m_extras.lastLoyalty)
            {
                m_extras.loyaltyGained += loyalty - m_extras.lastLoyalty;
                PushScene("loyalty", int32(m_world.selfId), 0, int64_t(loyalty) - m_extras.lastLoyalty);
            }
            m_extras.lastLoyalty = loyalty;
            m_extras.loyaltyKnown = true;
            break;
        }
        case WIZ_GENIE:
        {
            if (r.get<uint8>() != 1)
                return;
            const uint8 sub = r.get<uint8>();
            if (sub == 1 || sub == 6)
            {
                const int16 points = r.get<int16>();
                if (points >= 0)
                    m_extras.geniePoints = points;
            }
            else if (sub == 4 || sub == 5)
            {
                const int16 status = r.get<int16>();
                m_extras.geniePoints = r.get<int16>();
                if (status == 1)
                    m_extras.genieActive = sub == 4;
                LOG_INFO("[{}] Genie {} ({})", GetName(), sub == 4 ? "başladı" : "durdu", status == 1 ? "kabul" : "ret");
            }
            else if (sub == 8)
            {
                r.get<uint8>();
                m_extras.geniePoints = r.get<int16>();
            }
            break;
        }
        case WIZ_ZONEABILITY:
        {
            // 1: [E10 u8][düşmanlık modu u8][E11 u8][vergi i16][6C8 u8?] (eski ebApp nativeE0C)
            // 2: [tür u8][durum u8] tür 1-6 olumsuz etki, durum 1 başladı
            const uint8 sub = r.get<uint8>();
            if (sub == 1)
            {
                r.get<uint8>();
                const int16 mode = r.get<uint8>();
                if (mode != m_world.zoneAbility)
                {
                    m_world.zoneAbility = mode;
                    ++m_world.revision;
                }
                return;
            }
            if (sub != 2)
                return;
            const uint8 type = r.get<uint8>();
            const uint8 behavior = r.get<uint8>();
            if (type < 1 || type > 6)
                return;
            const uint8 bit = uint8(1 << (type - 1));
            m_extras.zoneEffects = behavior == 1 ? uint8(m_extras.zoneEffects | bit) : uint8(m_extras.zoneEffects & ~bit);
            if (behavior != 1)
                m_assistant.OnPartyStatusClear(m_world.selfId);
            break;
        }
        case WIZ_MINING:
        {
            const uint8 sub = r.get<uint8>();
            if (sub == 18)
            {
                // Eğitim: [eylem u8] 1 [dakika u8] süre geri yüklenir, 2 tur tamamlandı (süre sıfırlanır), 3 [EXP u32]
                const int64_t now = SteadyMs();
                TrainingClock(now);
                const uint8 action = r.get<uint8>();
                if (action == 1)
                {
                    const uint8 minutes = r.get<uint8>();
                    if (m_extras.trainingRunning && minutes)
                    {
                        m_extras.trainingElapsedMs = int64_t(minutes) * 60000;
                        m_extras.trainingSince = now;
                    }
                }
                else if (action == 2)
                {
                    if (m_extras.trainingRunning)
                    {
                        ++m_extras.trainingCount;
                        m_extras.trainingElapsedMs = 0;
                        m_extras.trainingSince = now;
                    }
                }
                else if (action == 3)
                {
                    const uint32 exp = r.get<uint32>();
                    if (m_extras.trainingRunning && exp)
                        m_extras.trainingExp = exp;
                }
                else
                    return;
                break;
            }
            if (sub != 1 && sub != 2 && sub != 3 && sub != 6 && sub != 7 && sub != 8)
                return;
            const int16 status = r.get<int16>();
            if (status != 1)
            {
                if (sub == 1 || sub == 6 || sub == 3 || sub == 8)
                    m_extras.miningActive = false;
                m_extras.miningStatus = std::format("reddedildi (kod {})", status);
                break;
            }
            const int32 actor = r.get<int32>();
            if (uint32(actor) != m_world.selfId)
                return; // başka oyuncunun animasyonu
            if (sub == 1 || sub == 6)
            {
                m_extras.miningActive = true;
                m_extras.miningStatus = sub == 1 ? "kazıyor" : "balık tutuyor";
            }
            else if (sub == 3 || sub == 8)
            {
                m_extras.miningActive = false;
                m_extras.miningStatus = "durdu";
            }
            break;
        }
        case WIZ_CLASS_CHANGE:
        {
            const uint8 sub = r.get<uint8>();
            if (sub != 2 || r.remaining() < 1) // 2 = CLASS_CHANGE_RESULT
                return;
            const uint8 result = r.get<uint8>();
            if (result == 1) // RESULT_SUCCESS: 10. seviye ilk sınıf yükseltme (skill açma) onaylandı
            {
                int16 nextClass = 0;
                switch (m_state.classId)
                {
                case 101: nextClass = 105; break; // Karus Warrior -> Berserker
                case 102: nextClass = 107; break; // Karus Rogue -> Hunter
                case 103: nextClass = 109; break; // Karus Mage -> Sorcerer
                case 104: nextClass = 111; break; // Karus Priest -> Shaman
                case 201: nextClass = 205; break; // El Morad Warrior -> Blade
                case 202: nextClass = 207; break; // El Morad Rogue -> Ranger
                case 203: nextClass = 209; break; // El Morad Mage -> Mage
                case 204: nextClass = 211; break; // El Morad Priest -> Cleric
                default: break;
                }
                if (nextClass > 0)
                {
                    const int16 prevClass = m_state.classId;
                    m_state.classId = nextClass;
                    Packet out(WIZ_CLASS_CHANGE);
                    out << uint8(2) << nextClass;
                    SendGame(out);
                    UpdateInfo([&](CharacterInfo& info) { m_state.Fill(info); });
                    LOG_INFO("[{}] Sınıf yükseltildi (Job Change / Skill açma): {} -> {}", GetName(), prevClass, nextClass);
                }
                else
                {
                    LOG_INFO("[{}] Sınıf yükseltme (WIZ_CLASS_CHANGE) onaylandı (mevcut sınıf: {})", GetName(), m_state.classId);
                }
            }
            else if (result == 2)
                LOG_WARN("[{}] Sınıf yükseltme: seviye henüz yetersiz (NOT_YET)", GetName());
            else if (result == 3)
                LOG_INFO("[{}] Sınıf zaten yükseltilmiş (ALREADY)", GetName());
            else if (result == 4)
                LOG_WARN("[{}] Sınıf yükseltme sunucu tarafından reddedildi (FAILURE)", GetName());
            break;
        }
        default:
            return;
        }
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] 0x{:02X} paketi okunamadı: {} ({})", GetName(), packet.GetOpcode(), ex.what(), packet.ToHex());
    }
}

nlohmann::json PlayerCharacter::ExtrasJson() const
{
    const int64_t elapsed = m_extras.startedAt ? SteadyMs() - m_extras.startedAt : 0;
    return {
        {"session", {{"seconds", elapsed / 1000}, {"exp", m_extras.expGained}, {"coins", m_extras.coinsGained},
                        {"loyalty", m_extras.loyaltyGained}, {"kills", m_extras.kills},
                        {"expPerHour", elapsed > 60000 ? m_extras.expGained * 3600000 / uint64(elapsed) : 0}}},
        {"genie", {{"points", m_extras.geniePoints}, {"active", m_extras.genieActive}, {"status", m_extras.genieStatus}}},
        {"effects", SelfEffects()},
        {"partyLoot", {{"sent", m_partyLoot.sent}, {"received", m_partyLoot.received}, {"claimed", m_partyLoot.own},
                          {"claims", m_partyLoot.claims.size()}}},
        {"training", {{"active", m_extras.trainingRunning},
                         {"elapsedSeconds", m_extras.trainingRunning ? (m_extras.trainingElapsedMs + SteadyMs() - m_extras.trainingSince) / 1000 : 0},
                         {"count", m_extras.trainingCount}, {"experience", m_extras.trainingExp}}},
        {"mining", {{"active", m_extras.miningActive}, {"mode", m_extras.miningMode == 1 ? "mine" : m_extras.miningMode == 6 ? "fish" : ""},
                       {"status", m_extras.miningStatus}}},
        {"points", {{"stat", m_state.freeStatPoints}, {"skill", m_state.skillPoints[0]}, {"stats", m_state.stats}, {"statBonus", m_state.statBonus},
                       {"level", m_state.level},
                       {"trees", {m_state.skillPoints[5], m_state.skillPoints[6], m_state.skillPoints[7], m_state.skillPoints[8]}}}},
    };
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionStatAdd(const nlohmann::json& args)
{
    const int type = args.value("type", 0);
    const int count = args.value("count", 1);
    if (type < 1 || type > 5)
        throw std::runtime_error("type 1-5 olmalı (STR, HP, DEX, INT, MP)");
    if (count < 1 || count > m_state.freeStatPoints)
        throw std::runtime_error(std::format("Dağıtılabilir stat puanı: {}", m_state.freeStatPoints));
    // İstemci her puanı ayrı paketle gönderir: [tür u8][1 i16]
    for (int n = 0; n < count; ++n)
    {
        Packet p(WIZ_STAT_POINT_CHANGE);
        p << uint8(type) << int16(1);
        SendGame(p);
    }
    m_state.freeStatPoints = int16(m_state.freeStatPoints - count);
    RefreshInfo();
    ++m_world.revision;
    return {{"remaining", m_state.freeStatPoints}};
}

nlohmann::json PlayerCharacter::ActionSkillPointAdd(const nlohmann::json& args)
{
    const int tree = args.value("tree", 0);
    const int count = args.value("count", 1);
    if (tree < 5 || tree > 8)
        throw std::runtime_error("tree 5-8 olmalı");
    if (count < 1 || count > m_state.skillPoints[0])
        throw std::runtime_error(std::format("Dağıtılabilir skill puanı: {}", m_state.skillPoints[0]));
    // [ağaç u8]; sunucu yalnızca düzeltme gerekirse yanıtlar (WIZ_SKILL_POINT_CHANGE)
    for (int n = 0; n < count; ++n)
    {
        Packet p(WIZ_SKILL_POINT_CHANGE);
        p << uint8(tree);
        SendGame(p);
    }
    m_state.skillPoints[0] = uint8(m_state.skillPoints[0] - count);
    m_state.skillPoints[tree] = uint8(m_state.skillPoints[tree] + count);
    ++m_world.revision;
    return {{"remaining", m_state.skillPoints[0]}, {"tree", m_state.skillPoints[tree]}};
}

nlohmann::json PlayerCharacter::ActionGenie(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Genie 1298 sunucularında desteklenmiyor");
    const std::string mode = args.value("mode", std::string());
    Packet p(WIZ_GENIE);
    p << uint8(1);
    if (mode == "start")
    {
        if (m_world.dead)
            throw std::runtime_error("Karakter ölü");
        if (m_extras.geniePoints == 0)
            throw std::runtime_error("Genie puanı yok; önce şarj edin");
        p << uint8(4);
    }
    else if (mode == "stop")
        p << uint8(5);
    else if (mode == "charge")
    {
        uint32 item = 0;
        for (uint32 candidate : kGenieChargeItems)
            if (std::any_of(m_state.inventory.begin(), m_state.inventory.end(), [&](const ItemSlot& s) { return s.id == candidate && s.count > 0; }))
            {
                item = candidate;
                break;
            }
        if (!item)
            throw std::runtime_error("Envanterde Genie şarj eşyası yok");
        p << uint8(1) << item;
    }
    else
        throw std::runtime_error("mode start, stop veya charge olmalı");
    SendGame(p);
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionFriendsRefresh(const nlohmann::json&)
{
    if (!m_world.isKo1298 && m_social.Friends().empty())
        throw std::runtime_error("Arkadaş listesi boş");
    SendGame(MakeFriendRefreshPacket(m_social.Friends(), m_world.isKo1298));
    m_extras.nextFriendRefreshAt = SteadyMs() + 30000;
    return {{"sent", m_social.Friends().size()}};
}

nlohmann::json PlayerCharacter::ActionMining(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Madencilik / balıkçılık 1298 sunucularında desteklenmiyor");
    const std::string mode = args.value("mode", std::string());
    if (mode == "stop")
    {
        Packet p(WIZ_MINING);
        p << uint8(m_extras.miningMode == 6 ? 8 : 3);
        SendGame(p);
        m_extras.miningActive = false;
        m_extras.miningMode = 0;
        return {{"sent", true}};
    }
    if (mode != "mine" && mode != "fish")
        throw std::runtime_error("mode mine, fish veya stop olmalı");
    if (m_world.dead || IsMoving() || m_combat.castingSkill || m_combat.sitting)
        throw std::runtime_error("Karakter ölü, yürüyor, büyü yapıyor veya oturuyor");
    if (!HoldsTool(m_state, mode == "mine" ? 61 : 63))
        throw std::runtime_error(mode == "mine" ? "Elde kazma yok" : "Elde olta yok");
    if (std::none_of(m_state.inventory.begin(), m_state.inventory.end(), [](const ItemSlot& s) { return s.id == 0; }))
        throw std::runtime_error("Envanterde boş yer yok");
    m_extras.miningMode = mode == "mine" ? 1 : 6;
    m_extras.attemptIntervalMs = std::clamp(args.value("intervalMs", 5000), 5000, 60000);
    m_extras.nextAttemptAt = SteadyMs() + m_extras.attemptIntervalMs;
    Packet p(WIZ_MINING);
    p << m_extras.miningMode;
    SendGame(p);
    m_extras.miningStatus = "başlatılıyor";
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionSessionReset(const nlohmann::json&)
{
    m_extras.startedAt = SteadyMs();
    m_extras.expGained = m_extras.coinsGained = m_extras.loyaltyGained = 0;
    m_extras.kills = 0;
    ++m_world.revision;
    return {{"reset", true}};
}
