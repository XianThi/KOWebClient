// ============================================================================
//  NPC ve görev diyaloğu: NPC ile konuşma (WIZ_NPC_EVENT), NPC menüleri / görev pencereleri (WIZ_SELECT_MSG 0x55)
//  ve WIZ_QUEST 0x64 akışı (teklif listesi, seçim, kendiliğinden bildirim / teslim yanıtları, toplu yanıt).
//  Paket düzenleri Game/Progress.h'de; akış eski ManagerApp WorldInteraction.cpp (readQuests, readDialog,
//  questHelper, questProgress, queueQuestReply, QueueWorldQuest*, BuildWorldQuestProgressReply, BuildWorldCommand
//  npc.open / quest.select / dialog.select / dialog.close / quest.detail) ile aynıdır.
//  Manager metin göstermez: konuşma / menü / görev adlarını Web Data.db'den çözer.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/PacketReader.h"
#include "Game/Services.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace
{
constexpr float kTalkRange = 9.f;          // istemcinin NPC etkileşim üst sınırı (9.5)
constexpr int64_t kReplyRetryMs = 1000;
constexpr size_t kNotificationContexts = 128;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int ClassFamily(int classId)
{
    switch (classId % 100)
    {
    case 1: case 5: case 6: return 1;
    case 2: case 7: case 8: return 2;
    case 3: case 9: case 10: return 3;
    case 4: case 11: case 12: return 4;
    case 13: case 14: case 15: return 5;
    default: return 0;
    }
}

bool MonsterExchange(uint32 type)
{
    return type == 10 || type == 12 || type == 30 || type == 32;
}

bool AllSatisfied(const std::vector<QuestObjective>& objectives)
{
    return !objectives.empty() && std::all_of(objectives.begin(), objectives.end(),
        [](const QuestObjective& o) { return o.required > 0 && o.current >= o.required; });
}

nlohmann::json ExchangeItem(uint32 id, int64_t count, size_t slot)
{
    return {{"itemId", id}, {"count", count}, {"slot", slot}};
}

std::string Text(uint32 id, const char* fallback)
{
    return GameData::Get().Text(id, fallback);
}
} // namespace

// ------------------------------------------------------------------------------------------------
// Quest_Helper seçimi ve görev hedefleri
// ------------------------------------------------------------------------------------------------

uint32 PlayerCharacter::QuestHelper(uint16 questId, int status, uint32 npcGroup) const
{
    // 007A7D05 arama dizini, 00577980 karşılaştırıcı: satır sırasıyla ilk uyan
    const int family = ClassFamily(m_state.classId);
    for (const auto& row : GameData::Get().questHelpers)
    {
        if (row.questId != questId || (npcGroup && uint32(row.npcId) != npcGroup) || int(row.status) != status)
            continue;
        if (row.classKey != family && row.classKey != 5)
            continue;
        if (row.nation != m_state.nation && row.nation != 3)
            continue;
        if (row.nativeType == 1 && row.requiredLevel < m_state.level && (status < 0 || status > 4))
            continue;
        return row.id;
    }
    return 0;
}

bool PlayerCharacter::QuestInputCount(uint32 itemId, int64_t& current) const
{
    // 94CA14: yalnız 900000000 Noah'tır; sanal kaynaklar (EXP, NP ...) tamamlanmayı kanıtlamaz
    if (itemId == kCoinItem)
    {
        current = m_state.coins;
        return true;
    }
    switch (itemId)
    {
    case 900001000: case 900002000: case 900003000: case 900004000: case 900005000: case 900006000: case 900007000:
    case 900008000: case 900009000: case 900010000: case 900011000: case 900012000: case 900016000:
        return false;
    }
    const ItemBasicRow* basic = GameData::Get().FindItemBasic(itemId);
    if (!basic)
        return false;
    const bool duration = basic->countable == 255;
    current = 0;
    auto count = [&](const auto& slots) {
        for (const auto& slot : slots)
            if (slot.id == itemId)
                current += duration ? std::max<int>(0, slot.durability) : uint16(slot.count);
    };
    count(m_state.inventory);
    count(m_state.magicBagItems);
    return true;
}

void PlayerCharacter::RefreshObjectives(uint16 id)
{
    const auto found = m_progress.quests.find(id);
    if (found == m_progress.quests.end())
        return;
    QuestProgress& quest = found->second;
    const auto records = m_progress.counterRecords.find(id);
    if (records != m_progress.counterRecords.end())
        quest.counters = records->second;
    quest.objectives.clear();
    quest.complete = false;
    if (quest.status != 1)
        return;
    const QuestHelperRow* helper = GameData::Get().FindQuestHelper(QuestHelper(id, 1));
    if (!helper)
        return;
    const auto& data = GameData::Get();
    const auto exchange = data.questExchanges.find(helper->exchangeId);
    if (exchange == data.questExchanges.end())
        return;
    const QuestExchangeRow& ex = exchange->second;
    if (MonsterExchange(ex.type))
    {
        // 64/9 sayaçları: Quest_Monster_Exchange anahtarı item_count_1; eşik (_003 >> 24) & 15 grup
        if (records == m_progress.counterRecords.end())
            return;
        const auto groups = data.questMonsterExchanges.find(uint32(ex.items[0].second));
        if (groups == data.questMonsterExchanges.end())
            return;
        const unsigned threshold = (ex.packed >> 24) & 15;
        int64_t requiredTotal = 0, currentTotal = 0;
        unsigned satisfied = 0;
        for (size_t i = 0; i < 4; ++i)
        {
            const auto& g = groups->second[i];
            requiredTotal += g.required;
            currentTotal += quest.counters[i];
            if (g.required > 0)
            {
                satisfied += quest.counters[i] >= g.required;
                quest.objectives.push_back({1, uint32(std::max(0, g.monsters[0])), quest.counters[i], g.required});
            }
        }
        quest.complete = (threshold && satisfied >= threshold) || currentTotal >= requiredTotal;
        if (quest.objectives.empty())
            quest.complete = false;
        return;
    }
    // 94EC60 -> 94C9E0: eşya görevleri envanterden (ekipman ve banka sayılmaz); sayfalı değişim kapsam dışı
    if (ex.packed)
        return;
    for (size_t slot = 0; slot < 5; ++slot)
    {
        const auto [itemId, required] = ex.items[slot];
        if (!itemId)
            break;
        int64_t current = 0;
        if (required <= 0 || !QuestInputCount(itemId, current))
        {
            quest.objectives.clear();
            return;
        }
        quest.objectives.push_back({2, itemId, current, required});
    }
    quest.complete = AllSatisfied(quest.objectives);
}

// ------------------------------------------------------------------------------------------------
// Görev durumu ve kendiliğinden yanıtlar
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::SetQuestStatus(uint16 id, uint8 status)
{
    auto& p = m_progress;
    const auto prior = p.quests.find(id);
    const int priorStatus = prior != p.quests.end() ? prior->second.status : -1;
    // Hazırdan etkine düşen görev yeniden tamamlanabilir; sıfırlanan / yeniden alınan görevin sayaçları silinir
    if (status == 1 && priorStatus == 3)
        p.completions.erase(id);
    if (status == 0 || (status == 1 && priorStatus == 2))
    {
        p.counterRecords.erase(id);
        p.completions.erase(id);
        std::erase_if(p.replies, [&](const QuestReply& r) { return r.subtype == 4 && r.questId == id; });
        if (prior != p.quests.end())
            prior->second.counters = {};
    }
    if (status == 0)
        p.quests.erase(id);
    else
        p.quests[id].status = status;
    if (auto c = p.completions.find(id); c != p.completions.end())
    {
        if (status == 2 || status == 3)
            c->second.state = "confirmed";
        else if (status != c->second.questStatus && c->second.state == "queued")
            c->second.state = "cancelled";
    }
    RefreshObjectives(id);
}

void PlayerCharacter::QueueQuestReply(uint8 subtype, uint16 id, uint32 helper)
{
    auto& p = m_progress;
    if (!helper)
        return;
    if (subtype == 4)
    {
        const auto quest = p.quests.find(id);
        if (quest == p.quests.end() || quest->second.status != 1 || !AllSatisfied(quest->second.objectives))
            return;
        if (const auto c = p.completions.find(id); c != p.completions.end()
            && (c->second.state == "queued" || c->second.state == "sent" || c->second.state == "confirmed"))
            return;
    }
    const uint64 seq = ++p.replySeq;
    p.replies.push_back({subtype, id, helper, seq});
    if (subtype == 4)
        p.completions[id] = {"queued", p.quests[id].status, seq};
}

void PlayerCharacter::QueueCompletedQuests(uint32 npcSsid)
{
    // 3 zaten 64/4 ile onaylandı, 2 teslim edildi: yalnız etkin (1) ve hedefleri tamam görevler
    if (!m_state.loaded || !m_progress.questsKnown)
        return;
    std::vector<uint16> ids;
    for (const auto& [id, quest] : m_progress.quests)
        ids.push_back(id);
    for (uint16 id : ids)
    {
        RefreshObjectives(id);
        const auto& quest = m_progress.quests[id];
        if (quest.status != 1 || !AllSatisfied(quest.objectives))
            continue;
        if (npcSsid)
        {
            const auto& helpers = GameData::Get().questHelpers;
            if (std::none_of(helpers.begin(), helpers.end(), [&](const QuestHelperRow& r) { return r.questId == id && r.npcId == int32(npcSsid); }))
                continue;
        }
        QueueQuestReply(4, id, QuestHelper(id, 1));
    }
}

void PlayerCharacter::QueueAutomaticQuest(const char* trigger)
{
    // 94E890: giriş listesi, seviye değişimi ve EXP güncellemesinde tek bir görev bildirimi (64/3)
    auto& p = m_progress;
    if (!m_state.loaded || !p.questsKnown)
        return;
    const std::string kind(trigger);
    if (kind == "experience")
    {
        const int map = m_world.zone * 10;
        if (map == 570 || map == 580 || map == 590 || map == 600 || map == 950)
            return;
    }
    const auto intro = p.quests.find(500);
    uint32 helper = 0;
    uint16 quest = 0;
    if (kind == "login" && intro == p.quests.end())
    {
        quest = 500;
        helper = QuestHelper(500, 1);
    }
    else
    {
        if (intro == p.quests.end() || intro->second.status != 2)
            return;
        const int family = ClassFamily(m_state.classId);
        const QuestHelperRow* best = nullptr;
        for (const auto& row : GameData::Get().questHelpers) // satır sırasıyla
        {
            const int level = row.requiredLevel;
            const int mode = row.prerequisiteMode;
            if (!row.questId || row.status != 255 || level > m_state.level || level + 5 < m_state.level
                || (level == m_state.level && row.requiredExperience > int64_t(m_state.experience))
                || (row.nation != m_state.nation && row.nation != 3) || (row.classKey != family && row.classKey != 5)
                || !row.parameter014 || mode == 2 || mode == 4 || p.quests.contains(row.questId))
                continue;
            const int c = m_state.classId;
            if (row.nativeType == 255 && c != 113 && c != 114 && c != 115 && c != 213 && c != 214 && c != 215)
                continue;
            if (row.prerequisiteQuest)
            {
                const auto prior = p.quests.find(uint16(row.prerequisiteQuest));
                if (prior == p.quests.end() || prior->second.status != 2)
                    continue;
            }
            if (best)
            {
                const int oldType = best->nativeType, type = row.nativeType;
                if (oldType > type)
                {
                    if (oldType == 255)
                        continue;
                }
                else
                {
                    if (oldType < type && type != 255)
                        continue;
                    if (best->requiredLevel > level)
                        continue;
                    if (best->requiredLevel == level && best->requiredExperience > row.requiredExperience)
                        continue;
                }
            }
            best = &row;
        }
        if (best)
        {
            helper = best->id;
            quest = best->questId;
        }
    }
    if (!helper || p.sentAutomatic.contains(helper))
        return;
    if (std::any_of(p.replies.begin(), p.replies.end(), [&](const QuestReply& r) { return r.subtype == 3 && r.helper == helper; }))
        return;
    QueueQuestReply(3, quest, helper);
}

void PlayerCharacter::FlushQuestReplies(int64_t now)
{
    auto& p = m_progress;
    if (now < p.replyRetryAt || !m_state.loaded)
        return;
    auto remember = [&](uint32 helper) {
        // Gönderilen yanıtın (görev, NPC) bağlamı: sunucunun bu yanıta açtığı pencere kendiliğinden bildirimdir
        if (const QuestHelperRow* row = GameData::Get().FindQuestHelper(helper))
        {
            std::erase_if(p.notifications, [&](const auto& n) { return n.first == row->questId && n.second == uint32(row->npcId); });
            p.notifications.push_back({row->questId, uint32(row->npcId)});
            while (p.notifications.size() > kNotificationContexts)
                p.notifications.pop_front();
        }
    };
    while (!p.replies.empty())
    {
        const QuestReply reply = p.replies.front();
        p.replies.pop_front();
        if (reply.subtype == 4)
        {
            RefreshObjectives(reply.questId);
            const auto quest = p.quests.find(reply.questId);
            const auto owner = p.completions.find(reply.questId);
            if (quest == p.quests.end() || quest->second.status != 1 || owner == p.completions.end() || owner->second.state != "queued"
                || owner->second.seq != reply.seq)
                continue;
            if (!AllSatisfied(quest->second.objectives))
            {
                owner->second.state = "cancelled";
                continue;
            }
        }
        Packet packet(WIZ_QUEST);
        packet << reply.subtype << reply.helper;
        SendGame(packet);
        if (reply.subtype == 3)
            p.sentAutomatic.insert(reply.helper);
        else
            p.completions[reply.questId].state = "sent";
        remember(reply.helper);
        LOG_INFO("[{}] Görev yanıtı 64/{}: görev {} (helper {})", GetName(), int(reply.subtype), reply.questId, reply.helper);
        ++m_world.revision;
    }
    if (!p.progressReplyPending)
        return;
    std::vector<uint32> helpers;
    for (uint16 id : p.completionQueue)
    {
        const auto quest = p.quests.find(id);
        const uint32 helper = quest != p.quests.end() ? QuestHelper(id, quest->second.status) : 0;
        if (!helper)
        {
            // Yetkili görev listesi / helper satırı bekleniyor: 1 sn sonra yeniden
            p.replyRetryAt = now + kReplyRetryMs;
            return;
        }
        helpers.push_back(helper);
    }
    p.progressReplyPending = false;
    p.completionQueue.clear();
    if (helpers.empty() || helpers.size() > INT16_MAX)
        return;
    Packet packet(WIZ_QUEST);
    packet << uint8(14) << int16(helpers.size());
    for (uint32 helper : helpers)
    {
        packet << helper;
        remember(helper);
    }
    SendGame(packet);
    LOG_INFO("[{}] Görev yanıtı 64/14: {} görev", GetName(), helpers.size());
    ++m_world.revision;
}

// ------------------------------------------------------------------------------------------------
// 64/7: NPC görev teklifleri
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::OpenQuestList(uint32 talkId, uint16 npcSsid)
{
    auto& p = m_progress;
    QuestDialog d;
    d.open = true;
    d.kind = "questList";
    d.talkId = talkId;
    d.npcSsid = npcSsid;
    d.requiresRange = true;
    if (p.talk.active && m_world.npcs.contains(p.talk.npcId) && m_world.npcs.at(p.talk.npcId).ssid == npcSsid)
        d.npcId = p.talk.npcId;
    d.seq = ++p.dialogSeq;
    // 0094D530: aynı dışlama grubunda etkin (1/3) başka görev bu teklifi engeller
    const auto& helpers = GameData::Get().questHelpers;
    std::map<uint32, uint16> activeGroups;
    for (const auto& row : helpers)
        if (row.exclusionGroup)
            if (const auto q = p.quests.find(row.questId); q != p.quests.end() && (q->second.status == 1 || q->second.status == 3))
                activeGroups.emplace(row.exclusionGroup, row.questId);
    const int family = ClassFamily(m_state.classId);
    for (const auto& row : helpers)
    {
        const uint16 id = row.questId;
        if (!id || row.status != 4 || (row.npcId != -1 && row.npcId != int32(npcSsid)) || row.requiredLevel > m_state.level
            || (row.requiredLevel == m_state.level && row.requiredExperience > int64_t(m_state.experience))
            || (row.nation != 3 && row.nation != m_state.nation) || (row.classKey != 5 && row.classKey != family))
            continue;
        if (const auto ex = activeGroups.find(row.exclusionGroup); ex != activeGroups.end() && ex->second != id)
            continue;
        const auto current = p.quests.find(id);
        if (current != p.quests.end() && current->second.status == 2)
            continue;
        const int status = current == p.quests.end() ? 4 : current->second.status;
        const uint32 selected = QuestHelper(id, status, npcSsid);
        if (!selected)
            continue;
        if (row.prerequisiteQuest)
        {
            const auto previous = p.quests.find(uint16(row.prerequisiteQuest));
            if (previous == p.quests.end() || (row.prerequisiteMode == 5 ? previous->second.status < 1 : previous->second.status != 2))
                continue;
        }
        if (std::any_of(d.options.begin(), d.options.end(), [&](const QuestDialog::Option& o) { return o.questId == id; }))
            continue;
        QuestDialog::Option option;
        option.index = uint32(d.options.size());
        option.questId = id;
        option.helper = selected;
        option.status = current == p.quests.end() ? 0 : current->second.status;
        option.guideId = row.guideId;
        d.options.push_back(option);
    }
    p.dialog = std::move(d);
    if (m_npc.kind == "talk")
        m_npc.waiting = false, m_npc.lastResult = "görev listesi";
}

// ------------------------------------------------------------------------------------------------
// 0x55: NPC menüsü / görev penceresi
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::FillExchange(QuestDialog& d, uint32 exchangeId)
{
    const auto& data = GameData::Get();
    const auto found = data.questExchanges.find(exchangeId);
    if (found == data.questExchanges.end())
        return;
    const QuestExchangeRow& ex = found->second;
    d.exchangeId = ex.id;
    d.exchangeType = ex.type;
    d.requirements = d.rewards = d.bonusRewards = d.pages = nlohmann::json::array();
    d.rewardChoiceRequired = ex.type == 11 || ex.type == 12;
    d.bonusChoiceRequired = false;
    if (ex.packed)
    {
        // D332B2 -> D2C9C0: sayfalı değişim; paket nibble'ları girdi / çıktı kombinasyonlarını seçer
        static constexpr unsigned combinations[] = {1, 2, 3, 4, 1, 2, 1, 3, 1, 4, 2, 3, 2, 4, 3, 4, 1, 2, 3, 1, 2, 4, 1, 3, 4, 2, 3, 4, 1, 2, 3, 4};
        const unsigned layout = (ex.packed >> 24) & 15;
        const unsigned count = layout == 2 ? 6 : 4;
        const unsigned inputWidth = layout, inputOffset = layout == 1 ? 0 : layout == 2 ? 4 : 16;
        d.rewardMetadata = false;
        if (layout < 1 || layout > 3 || ex.type != 0)
            return;
        for (unsigned i = 0; i < count; ++i)
        {
            const unsigned code = (ex.packed >> (20 - 4 * i)) & 15;
            if (!code)
                continue;
            const unsigned outputWidth = code <= 4 ? 1 : code <= 10 ? 2 : code <= 14 ? 3 : 4;
            const unsigned outputOffset = code <= 4 ? code - 1 : code <= 10 ? code * 2 - 6 : code <= 14 ? code * 3 - 17 : 28;
            nlohmann::json page = {{"index", d.pages.size()}, {"nativePage", i + 1}, {"requirements", nlohmann::json::array()},
                {"rewards", nlohmann::json::array()}};
            auto append = [&](const char* name, unsigned source) {
                if (source < 1 || source > 10)
                    return;
                const auto [id, n] = ex.items[source - 1];
                if (id)
                    page[name].push_back(ExchangeItem(id, n, page[name].size()));
            };
            for (unsigned j = 0; j < inputWidth; ++j)
                append("requirements", combinations[inputOffset + i * inputWidth + j]);
            for (unsigned j = 0; j < outputWidth; ++j)
                append("rewards", combinations[outputOffset + j] + 5);
            d.pages.push_back(std::move(page));
        }
        if (d.pages.empty())
            return;
        d.requirements = d.pages[0]["requirements"];
        d.rewards = d.pages[0]["rewards"];
        d.rewardChoiceRequired = false;
        d.rewardMetadata = true;
        return;
    }
    d.rewardMetadata = true;
    for (size_t i = 0; i < 5; ++i)
    {
        const auto [id, n] = ex.items[i];
        if (!id)
            break; // girdi yuvaları bitişik
        if (!MonsterExchange(ex.type))
        {
            d.requirements.push_back(ExchangeItem(id, n, i));
            continue;
        }
        // D338E2 -> 55E320: adet Quest_Monster_Exchange anahtarıdır; dört grup, her biri 4 (yaratık, ulus) + sayı
        const auto groups = data.questMonsterExchanges.find(uint32(n));
        if (groups == data.questMonsterExchanges.end())
            continue;
        for (const auto& g : groups->second)
        {
            if (g.required <= 0 || d.requirements.size() >= 6)
                continue;
            const bool single = g.monsters[0] > 0 && !g.monsters[1] && !g.monsters[2] && !g.monsters[3];
            auto targets = nlohmann::json::array();
            for (size_t v = 0; v < 4; ++v)
                if (g.monsters[v] > 0 && (single || (g.nations[v] != 3 && (!g.nations[v] || g.nations[v] == m_state.nation))))
                    targets.push_back(g.monsters[v]);
            if (targets.empty())
                continue;
            auto item = ExchangeItem(id, g.required, d.requirements.size());
            item["kind"] = "monster";
            item["targets"] = std::move(targets);
            d.requirements.push_back(std::move(item));
        }
    }
    // D34B34: rastgele ödüllü türler "Random" (900004000) gösterir
    if ((ex.type >= 1 && ex.type <= 5) || ex.type == 15 || ex.type == 101)
    {
        d.rewards.push_back(ExchangeItem(900004000, 0, 0));
        return;
    }
    for (size_t i = 5; i < 10; ++i)
    {
        const auto [id, n] = ex.items[i];
        if (!id)
            break;
        d.rewards.push_back(ExchangeItem(id, n, i - 5));
    }
    // D341D9: premium EXP eşi
    if (ex.type == 20 || ex.type == 30 || ex.type == 32)
        for (size_t i = 8; i < 10 && d.rewards.size() < 6; ++i)
        {
            const auto [id, n] = ex.items[i];
            if (!id)
                break;
            if (id == 900001000)
            {
                auto item = ExchangeItem(900016000, n, d.rewards.size());
                item["premium"] = true;
                d.rewards.push_back(std::move(item));
            }
        }
    // D34554: aynı kimlikli Item_Exchange_exp ek ödülleri
    if (const auto bonus = data.questBonusExchanges.find(ex.id); bonus != data.questBonusExchanges.end())
    {
        d.bonusChoiceRequired = bonus->second.type == 11 || bonus->second.type == 12;
        for (size_t i = 0; i < 5; ++i)
        {
            const auto [id, n] = bonus->second.items[i];
            if (!id)
                break;
            d.bonusRewards.push_back(ExchangeItem(id, n, i));
        }
    }
}

bool PlayerCharacter::ActiveItemScript(const QuestDialog& d, uint32 helperId) const
{
    // Sunucu betiği görev etkin (1) iken telafi düğmesi (menü 41) sunabilir: yalnız bu düğmeye izin verir
    if (!helperId || d.subtype != 4 || d.viewerStatus != 1 || d.automaticNotification)
        return false;
    if (std::none_of(d.options.begin(), d.options.end(), [](const QuestDialog::Option& o) { return o.index == 0 && o.id == 41; }))
        return false;
    const QuestHelperRow* helper = GameData::Get().FindQuestHelper(helperId);
    if (!helper || helper->status != 1 || helper->questId != d.questId || uint32(helper->npcId) != d.npcSsid)
        return false;
    if (helper->script.empty() || std::vector<uint8>(helper->script.begin(), helper->script.end()) != d.context)
        return false;
    const auto ex = GameData::Get().questExchanges.find(helper->exchangeId);
    if (ex == GameData::Get().questExchanges.end() || ex->second.type != 0 || ex->second.packed != 0)
        return false;
    unsigned inputs = 0;
    for (size_t slot = 0; slot < 5; ++slot)
    {
        const auto [id, needed] = ex->second.items[slot];
        if (!id)
            break;
        int64_t held = 0;
        if (needed <= 0 || id == kCoinItem || !QuestInputCount(id, held) || held < needed)
            return false;
        ++inputs;
    }
    return inputs > 0;
}

void PlayerCharacter::RecvDialog(Packet& packet)
{
    auto& p = m_progress;
    PacketReader r(packet);
    QuestDialog d;
    if (m_world.isKo1298)
    {
        try
        {
            const int16 npcId = r.get<int16>();
            const uint32 talkId = r.get<uint32>();
            for (unsigned i = 0; i < 10 && r.remaining() >= 4; ++i)
            {
                const int32 menuId = r.get<int32>();
                if (menuId < 0)
                    continue;
                QuestDialog::Option option;
                option.index = i;
                option.rawSlot = i;
                option.id = menuId;
                d.options.push_back(option);
            }
            d.open = true;
            d.kind = "npc";
            d.talkId = talkId;
            d.npcId = npcId > 0 ? uint32(npcId) : p.talk.npcId;
            if (d.npcId && m_world.npcs.contains(d.npcId))
                d.npcSsid = m_world.npcs.at(d.npcId).ssid;
            d.requiresRange = !m_gate.waitingList && d.npcId != 0;
        }
        catch (const std::exception& ex)
        {
            LOG_WARN("[{}] 1298 0x55 NPC penceresi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
            return;
        }
        d.seq = ++p.dialogSeq;
        if (m_gate.waitingList)
        {
            m_gate.waitingList = false;
            m_gate.status = "gate seçim penceresi açıldı";
            d.requiresRange = false;
        }
        p.dialog = std::move(d);
        if (m_npc.kind == "talk")
            m_npc.waiting = false, m_npc.lastResult = "NPC penceresi açık";
        ++m_world.revision;
        return;
    }
    try
    {
        const uint32 npcSsid = r.get<uint32>();
        const uint8 kind = r.get<uint8>();
        const bool seed = kind == 1 || kind == 6 || kind == 8;
        const bool viewer = kind == 4 || kind == 5;
        if (!seed && !viewer && kind != 2 && kind != 3 && kind != 19 && kind != 20 && kind != 25)
        {
            LOG_DEBUG("[{}] 0x55/{}: ayrı istemci penceresi, okunmadı ({})", GetName(), int(kind), packet.ToHex());
            return;
        }
        const uint32 menuContext = r.get<uint32>(), talkId = r.get<uint32>();
        // D173B0: 2/3 on iki yuva; yalnız 20 D19D70 sekiz + ayrılmış; 19 on yuva
        const unsigned slots = seed || viewer ? 2 : kind == 20 ? 8 : kind == 19 ? 10 : 12;
        for (unsigned i = 0; i < slots; ++i)
        {
            const int32 menuId = r.get<int32>();
            if (menuId < 0 || ((seed || viewer) && !menuId))
                continue;
            QuestDialog::Option option;
            // D17970: dolu yuvalar sıkıştırılır (19 / 25 / tohum / pencere ham yuva indeksini kullanır)
            option.index = kind == 19 || kind == 25 || seed || viewer ? i : uint32(d.options.size());
            option.rawSlot = i;
            option.id = menuId;
            // D17CFD: 55/2 görev kimliği taşır (bağlam FFFFFFFF ve menü tablosunda varsa düz menü)
            const bool literal = menuContext == 0xFFFFFFFF && GameData::Get().questMenuIds.contains(uint32(menuId));
            if (kind == 2 && !literal && menuId > 0 && menuId <= 65535)
            {
                const uint16 id = uint16(menuId);
                const auto current = p.quests.find(id);
                option.questId = id;
                option.status = current == p.quests.end() ? 4 : current->second.status;
                option.helper = QuestHelper(id, option.status == 0 || option.status == 255 ? 4 : option.status);
                if (const QuestHelperRow* row = GameData::Get().FindQuestHelper(option.helper))
                    option.guideId = row->guideId;
            }
            d.options.push_back(option);
        }
        const unsigned reserved = seed || viewer ? 10 : kind == 20 ? 4 : kind == 19 ? 2 : 0;
        for (unsigned i = 0; i < reserved; ++i)
            r.get<uint32>();
        const uint8 length = r.get<uint8>();
        for (uint8 i = 0; i < length; ++i)
            d.context.push_back(r.get<uint8>());
        if (!r.empty())
            throw std::runtime_error("fazladan veri");

        d.open = true;
        d.kind = seed ? "seed" : viewer ? "questViewer" : "npc";
        d.subtype = kind;
        d.npcSsid = npcSsid;
        d.talkId = talkId;
        d.menuContext = menuContext;
        d.requiresRange = !seed && !viewer;
        // Yalnız konuşma bağındaki NPC çalışma zamanı aktörünü belirler
        if (p.talk.npcId && m_world.npcs.contains(p.talk.npcId) && uint32(m_world.npcs.at(p.talk.npcId).ssid) == npcSsid)
            d.npcId = p.talk.npcId;
        if (seed || viewer)
        {
            auto& t = p.talk;
            d.questId = uint16(menuContext);
            const auto current = p.quests.find(d.questId);
            d.viewerStatus = current == p.quests.end() ? 4 : current->second.status;
            d.viewerHelper = QuestHelper(d.questId, d.viewerStatus, npcSsid);
            const bool selectedReady = t.selQuest == d.questId && t.selStatus == 3 && t.selHelper == d.viewerHelper && t.ssid == npcSsid;
            const auto opening = t.opening.find(d.questId);
            const bool openingReady = opening != t.opening.end() && opening->second.first == 3 && opening->second.second == d.viewerHelper;
            const bool continued = t.continuation && t.contQuest == d.questId && t.contStatus == d.viewerStatus && t.contHelper == d.viewerHelper;
            const bool owns = t.active && t.ssid == npcSsid;
            d.operation = d.viewerStatus == 0 || d.viewerStatus == 4 ? "accept"
                : d.viewerStatus == 3 && d.viewerHelper && (kind == 5 || (owns && (selectedReady || openingReady))) ? "turn-in" : "inspect";
            const bool localSelection = t.selQuest == d.questId && t.selStatus == d.viewerStatus && t.selHelper == d.viewerHelper;
            const bool localOpening = opening != t.opening.end() && int(opening->second.first) == d.viewerStatus && opening->second.second == d.viewerHelper;
            const bool localOffer = t.active && t.action == "npc.talk" && (d.viewerStatus == 0 || d.viewerStatus == 4);
            const bool localReply = owns && (localSelection || localOpening || localOffer || continued);
            if (continued)
                t.continuation = false;
            // Kendi gönderdiğimiz 64/3 / 64/4 / 64/14 yanıtına sunucunun açtığı pencere
            for (auto it = p.notifications.begin(); it != p.notifications.end(); ++it)
                if (it->first == d.questId && it->second == npcSsid)
                {
                    if (!localReply)
                        d.automaticNotification = true;
                    p.notifications.erase(it);
                    break;
                }
            if (d.automaticNotification)
                d.operation = "inspect";
            if (d.viewerStatus == 1 && owns && localSelection && t.action == "quest.select" && ActiveItemScript(d, d.viewerHelper))
                d.operation = "script-action";
            d.replyExtraChoice = viewer;
            d.narrativeOnly = kind == 6; // 00951090: hikaye yerel açılır, 55 yanıtı yok
            if (viewer)
                if (const QuestHelperRow* row = GameData::Get().FindQuestHelper(QuestHelper(d.questId, d.viewerStatus)))
                    FillExchange(d, row->exchangeId);
        }
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] 0x55 NPC penceresi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
        return;
    }
    d.seq = ++p.dialogSeq;
    // Gate / portal açılırken gelen pencere: gate'in seçim penceresi (NPC menzili aranmaz)
    if (m_gate.waitingList)
    {
        m_gate.waitingList = false;
        m_gate.status = "gate seçim penceresi açıldı";
        d.requiresRange = false;
    }
    const uint32 ssid = d.npcSsid;
    p.dialog = std::move(d);
    if (m_npc.kind == "talk")
        m_npc.waiting = false, m_npc.lastResult = "NPC penceresi açık";
    if (ssid)
        QueueCompletedQuests(ssid);
    FlushQuestReplies(SteadyMs());
    ++m_world.revision;
}

void PlayerCharacter::RecvNpcSay(Packet& packet)
{
    auto& p = m_progress;
    PacketReader r(packet);
    QuestDialog d;
    try
    {
        if (r.remaining() >= 8)
        {
            r.get<uint32>();
            r.get<uint32>();
        }
        uint32 firstTalk = 0;
        for (unsigned i = 0; i < 10 && r.remaining() >= 4; ++i)
        {
            const uint32 talkId = r.get<uint32>();
            if (!firstTalk && talkId != 0 && talkId != 0xFFFFFFFFu)
                firstTalk = talkId;
        }
        if (!firstTalk)
            return;
        d.open = true;
        d.kind = "npc";
        d.talkId = firstTalk;
        d.npcId = p.talk.npcId;
        d.npcSsid = p.talk.ssid;
        d.narrativeOnly = true;
        d.requiresRange = false;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] 1298 0x56 NPC mesajı okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
        return;
    }
    d.seq = ++p.dialogSeq;
    p.dialog = std::move(d);
    if (m_npc.kind == "talk")
        m_npc.waiting = false, m_npc.lastResult = "NPC mesajı";
    ++m_world.revision;
}

// ------------------------------------------------------------------------------------------------
// JSON
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::DialogJson() const
{
    const auto& d = m_progress.dialog;
    nlohmann::json dialog = nullptr;
    if (d.open || d.pending)
    {
        auto options = nlohmann::json::array();
        for (const auto& o : d.options)
        {
            nlohmann::json row = {{"index", o.index}, {"id", o.id}};
            if (o.questId)
                row.update({{"questId", o.questId}, {"status", o.status}, {"helperId", o.helper}, {"guideId", o.guideId}});
            options.push_back(std::move(row));
        }
        dialog = {{"open", d.open}, {"pending", d.pending}, {"seq", d.seq}, {"kind", d.kind}, {"subtype", d.subtype},
            {"npcId", d.npcId}, {"npcSsid", d.npcSsid}, {"talkId", d.talkId}, {"menuContext", d.menuContext}, {"options", std::move(options)},
            {"requiresRange", d.requiresRange}};
        if (d.kind == "seed" || d.kind == "questViewer")
        {
            dialog.update({{"questId", d.questId}, {"questStatus", d.viewerStatus}, {"helperId", d.viewerHelper}, {"operation", d.operation},
                {"automatic", d.automaticNotification}, {"narrativeOnly", d.narrativeOnly}});
            if (const QuestHelperRow* row = GameData::Get().FindQuestHelper(d.viewerHelper))
                dialog["guideId"] = row->guideId;
            if (d.kind == "questViewer")
                dialog.update({{"exchangeId", d.exchangeId}, {"exchangeType", d.exchangeType}, {"rewardsKnown", d.rewardMetadata},
                    {"requirements", d.requirements}, {"rewards", d.rewards}, {"bonusRewards", d.bonusRewards}, {"pages", d.pages},
                    {"rewardChoice", d.rewardChoiceRequired}, {"bonusRewardChoice", d.bonusChoiceRequired}});
        }
        if (d.npcId && m_world.npcs.contains(d.npcId))
        {
            const auto& npc = m_world.npcs.at(d.npcId);
            dialog["npcName"] = npc.name;
            dialog["distance"] = std::hypot(npc.pos.x - m_world.pos.x, npc.pos.z - m_world.pos.z);
        }
    }
    auto objectives = nlohmann::json::object();
    for (const auto& [id, q] : m_progress.quests)
        if (!q.objectives.empty())
        {
            auto rows = nlohmann::json::array();
            for (const auto& o : q.objectives)
                rows.push_back({{"kind", o.kind == 1 ? "monster" : "item"}, {"id", o.id}, {"current", o.current}, {"required", o.required}});
            objectives[std::to_string(id)] = {{"complete", q.complete}, {"rows", std::move(rows)}};
        }
    return {{"dialog", std::move(dialog)}, {"questObjectives", std::move(objectives)}, {"questItems", m_progress.itemSummary},
        {"questMonster", m_progress.monsterInfo}, {"questClock", m_progress.clock},
        {"npcTalk", {{"npcId", m_npc.kind == "talk" ? m_npc.npcId : 0}, {"waiting", m_npc.kind == "talk" && m_npc.waiting},
                        {"result", m_npc.kind == "talk" ? m_npc.lastResult : std::string()}}}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::CloseNpcTalk(const std::string& reason)
{
    m_progress.dialog = {};
    m_progress.talk = {};
    if (m_npc.kind == "talk")
    {
        m_npc.waiting = false;
        m_npc.lastResult = reason;
    }
}

nlohmann::json PlayerCharacter::ActionNpcTalk(const nlohmann::json& args)
{
    const uint32 npcId = args.value("id", args.value("npcId", 0u));
    const auto it = m_world.npcs.find(npcId);
    if (it == m_world.npcs.end())
        throw std::runtime_error("NPC çevrede değil");
    if (m_trip.active)
        throw std::runtime_error("Hizmet gezisi sürüyor");
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    if (m_progress.dialog.pending && m_progress.dialog.open)
        throw std::runtime_error("Açık pencerenin yanıtı bekleniyor");
    const float distance = float(std::hypot(it->second.pos.x - m_world.pos.x, it->second.pos.z - m_world.pos.z));
    m_npc = {};
    m_npc.kind = "talk";
    m_npc.npcId = npcId;
    m_npc.lastResult = distance > kTalkRange ? "NPC'ye yürünüyor" : "NPC açılıyor";
    m_progress.dialog = {};
    m_progress.dialog.pending = true;
    m_progress.dialog.npcId = npcId;
    m_progress.dialog.seq = ++m_progress.dialogSeq;
    const uint32 ssid = it->second.ssid;
    ApproachNpc(npcId, [this, npcId, ssid](std::string error) {
        if (m_npc.kind != "talk" || m_npc.npcId != npcId)
            return;
        if (!error.empty())
        {
            m_npc.lastResult = error;
            m_progress.dialog.pending = false;
            ++m_world.revision;
            return;
        }
        // Açılıştaki görev durumları: sunucu liste açmadan doğrudan teslim penceresi gönderebilir
        TalkBinding t;
        t.npcId = npcId;
        t.ssid = ssid;
        t.active = true;
        t.action = "npc.talk";
        t.seq = m_progress.talk.seq + 1;
        for (const auto& [id, quest] : m_progress.quests)
            if (const uint32 helper = QuestHelper(id, quest.status, ssid))
                t.opening[id] = {quest.status, helper};
        m_progress.talk = std::move(t);
        SendGame(MakeNpcOpenPacket(npcId, m_world.isKo1298));
        m_npc.waiting = true;
        m_npc.waitUntil = SteadyMs() + 8000;
        m_npc.lastResult = "NPC yanıtı bekleniyor";
        ++m_world.revision;
    });
    ++m_world.revision;
    return {{"approaching", distance > kTalkRange}, {"distance", distance}};
}

nlohmann::json PlayerCharacter::ActionQuestSelect(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("1298 sunucularında görevler NPC diyaloğu üzerinden yürütülür");
    auto& d = m_progress.dialog;
    if (!d.open || d.kind != "questList" || d.pending)
        throw std::runtime_error("NPC görev listesi hazır değil");
    if (!d.npcId || !m_world.npcs.contains(d.npcId)
        || std::hypot(m_world.npcs.at(d.npcId).pos.x - m_world.pos.x, m_world.npcs.at(d.npcId).pos.z - m_world.pos.z) > kTalkRange)
        throw std::runtime_error("Önce görev NPC'sine yaklaşın");
    const int id = args.value("questId", 0);
    if (id <= 0 || id > 65535)
        throw std::runtime_error("Görev kimliği gerekli");
    const bool offered = std::any_of(d.options.begin(), d.options.end(), [&](const QuestDialog::Option& o) { return o.questId == id; });
    const auto current = m_progress.quests.find(uint16(id));
    const int status = current == m_progress.quests.end() ? 4 : current->second.status;
    if (!offered || status == 2)
        throw std::runtime_error("Görev bu NPC'de artık sunulmuyor");
    // D14DF2: geçerli durumun satırı betik dalını seçer (hazır görev için önbellekteki 4 satırı gönderilmez)
    const uint32 helper = QuestHelper(uint16(id), status, d.npcSsid);
    if (!helper)
        throw std::runtime_error("Görev bu NPC bağlamında uygun değil");
    Packet packet(WIZ_QUEST);
    packet << uint8(7) << helper;
    SendGame(packet);
    d.pending = true;
    auto& t = m_progress.talk;
    t.action = "quest.select";
    t.selQuest = uint16(id);
    t.selStatus = status;
    t.selHelper = helper;
    ++m_world.revision;
    return {{"sent", true}, {"helperId", helper}};
}

nlohmann::json PlayerCharacter::ActionDialogSelect(const nlohmann::json& args)
{
    auto& d = m_progress.dialog;
    auto& t = m_progress.talk;
    if (!d.open || d.pending)
        throw std::runtime_error("NPC penceresi hazır değil");
    if (d.requiresRange && (!d.npcId || !m_world.npcs.contains(d.npcId)
        || std::hypot(m_world.npcs.at(d.npcId).pos.x - m_world.pos.x, m_world.npcs.at(d.npcId).pos.z - m_world.pos.z) > kTalkRange))
        throw std::runtime_error("Önce NPC'ye yaklaşın");
    const int index = args.value("index", -1);
    const auto option = std::find_if(d.options.begin(), d.options.end(), [&](const QuestDialog::Option& o) { return int(o.index) == index; });
    if (index < 0 || index > 11 || option == d.options.end())
        throw std::runtime_error("Bu seçenek yok");
    if (m_world.isKo1298)
    {
        if (d.narrativeOnly)
            throw std::runtime_error("Bu NPC mesajının seçilebilir seçeneği yok");
        Packet packet(WIZ_SELECT_MSG);
        packet << uint8(index);
        d.open = false;
        d.pending = false;
        SendGame(packet);
        ++m_world.revision;
        return {{"sent", true}, {"index", index}};
    }
    const uint16 selectedQuest = option->questId;
    const bool viewer = d.kind == "questViewer";
    const bool completion = viewer && d.subtype == 5;
    if (((viewer && !completion) || d.kind == "seed") && index == 0)
    {
        if (!t.active || d.npcId != t.npcId)
            throw std::runtime_error("NPC bağlamı değişti; NPC'yi yeniden açın");
        const auto quest = m_progress.quests.find(d.questId);
        const int status = quest == m_progress.quests.end() ? 4 : quest->second.status;
        if (d.viewerStatus != status)
            throw std::runtime_error("Pencere açıldıktan sonra görev durumu değişti; NPC'yi yeniden açın");
        const uint32 helper = QuestHelper(d.questId, status, d.npcSsid);
        if (d.automaticNotification)
            throw std::runtime_error("Bu kendiliğinden görev bildirimi NPC teslim yanıtı değil");
        const bool readyScript = status == 3 && helper && d.viewerHelper == helper && d.operation == "turn-in";
        const bool activeScript = status == 1 && d.viewerHelper == helper && d.operation == "script-action" && t.selQuest == d.questId
            && t.selStatus == 1 && t.selHelper == helper && ActiveItemScript(d, helper);
        if (status != 0 && status != 4 && !readyScript && !activeScript)
            throw std::runtime_error("Bu görev betiği geçerli bir kabul ya da doğrulanmış teslim değil; NPC'yi yeniden açın");
    }
    // D2D4A2: tamamlama penceresinin ikinci düğmesi yalnız yerel kapatır
    if (completion && index == 1)
    {
        d.open = false;
        d.pending = false;
        ++m_world.revision;
        return {{"closed", true}};
    }
    if (d.narrativeOnly)
        throw std::runtime_error("Bu hikaye bildiriminin yanıtı yok");
    uint8 wire = uint8(index), extra = 255;
    if (completion)
    {
        if (!d.rewardMetadata)
            throw std::runtime_error("Görev ödül bilgisi yok; görevi yeniden açın");
        wire = 0;
        extra = 0; // D2D1D5: sabit ödüller 0 / 0
        auto pick = [&](const char* field, const nlohmann::json& rows) -> uint8 {
            if (!args.contains(field) || !args[field].is_number_integer())
                throw std::runtime_error(Text(7435, "Önce bir ödül seçin"));
            const int slot = args[field].get<int>();
            for (const auto& row : rows)
                if (row.value("slot", -1) == slot)
                    return uint8(slot);
            throw std::runtime_error("Seçilen ödül yok");
        };
        if (d.rewardChoiceRequired)
        {
            wire = pick("rewardChoice", d.rewards);
            extra = 255; // D2D445: yalnız normal seçimde ek indeks yok
        }
        if (d.bonusChoiceRequired)
            extra = pick("bonusRewardChoice", d.bonusRewards);
    }
    Packet packet(WIZ_SELECT_MSG);
    packet << wire << uint8(d.context.size());
    for (uint8 b : d.context)
        packet << b;
    if (d.replyExtraChoice)
        packet << extra;
    // D2D372 / D2D5F8: pencere kapanıp sıfırlandıktan sonra 55 gönderilir; 64/2 ayrıca yanıt beklemeden gelebilir
    if (d.kind == "seed" && !d.automaticNotification && (d.operation == "accept" || d.operation == "turn-in"))
    {
        t.continuation = true;
        t.contQuest = d.questId;
        t.contStatus = d.viewerStatus;
        t.contHelper = d.viewerHelper;
    }
    else if (viewer)
        t.continuation = false;
    d.pending = d.kind != "seed" && !viewer;
    if (d.requiresRange)
    {
        t.action = "dialog.select";
        if (selectedQuest)
        {
            const auto selected = m_progress.quests.find(selectedQuest);
            const int status = selected == m_progress.quests.end() ? 4 : selected->second.status;
            t.selQuest = selectedQuest;
            t.selStatus = status;
            t.selHelper = QuestHelper(selectedQuest, status, d.npcSsid);
        }
    }
    if (d.kind == "seed" || viewer || d.subtype == 19 || d.subtype == 25)
        d.open = false;
    SendGame(packet);
    ++m_world.revision;
    return {{"sent", true}, {"index", wire}};
}

nlohmann::json PlayerCharacter::ActionDialogClose(const nlohmann::json&)
{
    auto& d = m_progress.dialog;
    if (!d.automaticNotification && d.npcId == m_progress.talk.npcId)
        m_progress.talk.active = false;
    d.open = false;
    d.pending = false;
    if (m_npc.kind == "talk")
        m_npc.waiting = false;
    ++m_world.revision;
    return {{"closed", true}};
}

nlohmann::json PlayerCharacter::ActionQuestDetail(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("1298 sunucularında görev detayı NPC diyaloğu üzerinden açılır");
    const int id = args.value("questId", 0);
    const auto quest = m_progress.quests.find(uint16(std::clamp(id, 0, 65535)));
    if (id <= 0 || quest == m_progress.quests.end())
        throw std::runtime_error("Görev sunucudan gelmedi");
    const uint32 helper = QuestHelper(uint16(id), quest->second.status);
    if (!helper)
        throw std::runtime_error("Bu karakter ve görev durumu için Quest_Helper satırı yok");
    Packet packet(WIZ_QUEST);
    packet << uint8(6) << helper;
    SendGame(packet);
    // NPC'siz yeni bir pencere bağlamı
    m_progress.talk = {};
    m_progress.talk.action = "quest.detail";
    ++m_world.revision;
    return {{"sent", true}, {"helperId", helper}};
}
