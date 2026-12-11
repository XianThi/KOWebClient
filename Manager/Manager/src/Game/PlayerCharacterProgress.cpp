// ============================================================================
//  İlerleme: görevler, başarımlar / unvanlar, dönüşüm, klan simgeleri. Paket düzenleri Game/Progress.h'de.
//  Görev ve başarım adları / açıklamaları / hedefleri Web'de Data.db'den okunur; burada yalnız sunucunun
//  bildirdiği durumlar tutulur.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/PacketReader.h"
#include "Net/Crypto.h"

#include <algorithm>
#include <format>

namespace
{
constexpr uint8 kClanSymbol = 0x23;
constexpr int64_t kAchievementBatchMs = 300;
constexpr int64_t kAchievementStartDelayMs = 5000;
constexpr int64_t kMarkTimeoutMs = 5000;
constexpr int kMarkAttempts = 3;
constexpr size_t kMarkCache = 256;
constexpr int64_t kTransformRetryMs = 10000;
constexpr int kTransformFailures = 3;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Quest_Helper sınıf ailesi (eski ManagerApp classFamily): 1 savaşçı, 2 rogue, 3 büyücü, 4 rahip, 5 kurt adam / hepsi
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

std::string ResultText(uint32 textId, const char* fallback)
{
    return GameData::Get().Text(textId, fallback);
}

// Sunucu metinlerinde "%d" yer tutucusu (kalan saniye)
std::string WithSeconds(std::string text, int seconds)
{
    if (const auto at = text.find("%d"); at != std::string::npos)
        text.replace(at, 2, std::to_string(seconds));
    return text;
}

bool BlockedSummaryZone(uint16 zone)
{
    return zone == 370 || zone == 380 || zone == 390 || zone == 760;
}

int32 MarkKey(int16 clan, int16 version)
{
    return int32(uint32(uint16(clan)) << 16 | uint16(version));
}
} // namespace

// ------------------------------------------------------------------------------------------------
// Alınan paketler
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvQuest(Packet& packet)
{
    // Akış eski ManagerApp readQuests: tüm alt türler aday değerlere okunur, sonra işlenir
    auto& p = m_progress;
    PacketReader r(packet);
    uint8 sub = 0;
    try
    {
        sub = r.get<uint8>();
        if (m_state.isKo1298)
        {
            if (sub == 1)
            {
                const uint8 count = r.get<uint8>();
                p.quests.clear();
                for (uint8 n = 0; n < count && r.remaining() >= 3; ++n)
                {
                    const uint16 id = r.get<uint16>();
                    const uint8 status = r.get<uint8>();
                    p.quests[id].status = status;
                }
                p.questsKnown = true;
                ++m_world.revision;
            }
            else if (sub == 2)
            {
                const uint16 id = r.get<uint16>();
                const uint8 status = r.get<uint8>();
                p.quests[id].status = status;
                ++m_world.revision;
            }
            return;
        }
        switch (sub)
        {
        case 1:
        {
            const int16 count = r.get<int16>();
            if (count < 0 || count > 20000)
                throw std::runtime_error("Geçersiz görev sayısı");
            std::vector<std::pair<uint16, uint8>> list;
            for (int n = 0; n < count; ++n)
            {
                const uint16 id = r.get<uint16>();
                list.push_back({id, r.get<uint8>()});
            }
            // Liste yenilenir; sayaç kayıtları ayrı ömürlüdür (silinmez)
            p.quests.clear();
            for (const auto& [id, status] : list)
                SetQuestStatus(id, status);
            p.questsKnown = true;
            break;
        }
        case 2:
        {
            const uint16 id = r.get<uint16>();
            const uint8 status = r.get<uint8>();
            SetQuestStatus(id, status);
            break;
        }
        case 7:
        {
            const uint32 talkId = r.get<uint32>();
            const uint16 npcSsid = r.get<uint16>();
            OpenQuestList(talkId, npcSsid);
            break;
        }
        case 8:
        {
            // 008003B2: takvim (görev hedef listesi değil)
            nlohmann::json clock = {{"year", r.get<uint16>()}, {"month", r.get<uint8>()}, {"day", r.get<uint8>()}};
            clock["hour"] = r.get<uint8>();
            clock["minute"] = r.get<uint8>();
            clock["second"] = r.get<uint8>();
            p.clock = std::move(clock);
            break;
        }
        case 9:
        {
            const uint8 kind = r.get<uint8>();
            if (kind == 1)
            {
                const uint16 id = r.get<uint16>();
                std::array<int16, 4> v{};
                for (auto& c : v)
                    c = r.get<int16>();
                p.counterRecords[id] = v;
                RefreshObjectives(id);
                // 8005E0: canlı sayaç tamamlandıysa geçerli durumun helper'ıyla 64/4
                if (const auto q = p.quests.find(id); q != p.quests.end() && q->second.complete)
                    QueueQuestReply(4, id, QuestHelper(id, q->second.status));
            }
            else if (kind == 2)
            {
                const uint16 id = r.get<uint16>();
                const uint8 index = r.get<uint8>();
                const int16 value = r.get<int16>();
                if (index < 1 || index > 4)
                    throw std::runtime_error("Geçersiz görev sayacı");
                // Yalnız var olan kayıt değişir
                if (auto rec = p.counterRecords.find(id); rec != p.counterRecords.end())
                {
                    rec->second[index - 1] = value;
                    RefreshObjectives(id);
                    if (const auto q = p.quests.find(id); q != p.quests.end() && q->second.complete)
                        QueueQuestReply(4, id, QuestHelper(id, q->second.status));
                }
            }
            else if (kind == 3)
            {
                const uint8 mode = r.get<uint8>();
                const int16 count = r.get<int16>();
                if (count < 0 || count > 20000)
                    throw std::runtime_error("Geçersiz görev sayacı sayısı");
                std::vector<std::pair<uint16, std::array<int16, 4>>> rows;
                for (int n = 0; n < count; ++n)
                {
                    const uint16 id = r.get<uint16>();
                    std::array<int16, 4> v{};
                    for (auto& c : v)
                        c = r.get<int16>();
                    rows.push_back({id, v});
                }
                for (const auto& [id, v] : rows)
                {
                    p.counterRecords[id] = v;
                    RefreshObjectives(id);
                    // Gelen değerle tamamlanan kayıtlar kuyrukta (tekrarlar korunur); yalnız kip 2'de 64/14 ile yanıtlanır
                    if (const auto q = p.quests.find(id); q != p.quests.end() && q->second.complete)
                        p.completionQueue.push_back(id);
                }
                if (mode == 2 && !p.completionQueue.empty())
                    p.progressReplyPending = true;
            }
            else
                throw std::runtime_error("Bilinmeyen görev sayacı alt türü");
            break;
        }
        case 10:
        {
            // D25868: sekiz (eşya, adet) çifti; 5. yuvada eşya 0 ise adet okunmadan biter
            auto items = nlohmann::json::array();
            for (unsigned i = 0; i < 8; ++i)
            {
                const uint32 id = r.get<uint32>();
                if (i == 5 && !id)
                    break;
                const uint32 count = r.get<uint32>();
                if (id)
                    items.push_back({{"itemId", id}, {"count", count}, {"slot", i}});
            }
            p.itemSummary = {{"seq", p.itemSummary.is_object() ? p.itemSummary.value("seq", 0) + 1 : 1}, {"items", std::move(items)}};
            break;
        }
        case 11:
        {
            const uint32 descriptionId = r.get<uint32>();
            p.monsterInfo = {{"seq", p.monsterInfo.is_object() ? p.monsterInfo.value("seq", 0) + 1 : 1}, {"descriptionId", descriptionId}};
            break;
        }
        case 13:
        {
            const uint8 status = r.get<uint8>();
            p.questResult = status >= 1 && status <= 3 ? ResultText(7431 + status, "görev işlemi reddedildi") : "görev işlemi reddedildi";
            ++p.questResultSeq;
            // Genel hata: bekleyen pencere / seçim bağı bırakılır
            if (p.talk.action == "quest.select" || p.talk.action == "dialog.select")
                p.talk.active = false;
            p.dialog.pending = false;
            break;
        }
        default:
            return; // 8015B6: desteklenmeyen RX alt türleri gövde okunmadan yok sayılır
        }
        if (!r.empty())
            LOG_DEBUG("[{}] 64/{} paket sonunda {} bayt kaldı", GetName(), int(sub), r.remaining());
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Görev paketi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
        return;
    }
    if (!m_state.isKo1298)
    {
        if (sub == 1)
            QueueAutomaticQuest("login");
        if (sub == 1 || sub == 2 || sub == 9)
            QueueCompletedQuests(0);
        else if (sub == 7)
            QueueCompletedQuests(p.dialog.npcSsid);
        FlushQuestReplies(SteadyMs());
    }
    ++m_world.revision;
}

void PlayerCharacter::RecvAchievement(Packet& packet)
{
    PacketReader r(packet);
    try
    {
        const uint8 sub = r.get<uint8>();
        switch (sub)
        {
        case 3:
        {
            const int16 count = r.get<int16>();
            if (count < 0 || count > 4096)
                throw std::runtime_error("Geçersiz başarım sayısı");
            for (int n = 0; n < count; ++n)
            {
                auto& entry = m_progress.achievements[r.get<uint16>()];
                entry.status = r.get<uint8>();
                entry.counter0 = r.get<uint16>();
                entry.counter1 = r.get<uint16>();
            }
            break;
        }
        case 4:
            for (auto& v : m_progress.summaryCounters)
                v = r.get<uint32>();
            for (auto& v : m_progress.recentAchievements)
                v = r.get<uint16>();
            for (auto& v : m_progress.categoryCounts)
                v = r.get<uint16>();
            m_progress.summaryKnown = true;
            break;
        case 1:
        {
            const uint16 id = r.get<uint16>();
            m_progress.achievements[id].status = r.get<uint8>();
            m_progress.achievementResult = std::format("başarım tamamlandı ({})", id);
            break;
        }
        case 2:
        {
            const uint16 id = r.get<uint16>();
            const int16 status = r.get<int16>();
            if (status == 1)
            {
                m_progress.achievements[id].status = 5;
                m_progress.achievementResult = ResultText(11411, "ödül alındı");
            }
            else
                m_progress.achievementResult = ResultText(status == -1 ? 2301 : status == -2 ? 19383 : 1517, "ödül alınamadı");
            break;
        }
        case 6:
        case 7:
        {
            const uint16 id = r.get<uint16>();
            const int16 status = r.get<int16>();
            const bool start = sub == 6;
            if (status == 1)
                m_progress.achievementResult = std::format("süreli başarım {} ({})", start ? "başladı" : "iptal edildi", id);
            else if (status == -1)
                m_progress.achievementResult = ResultText(start ? 37239 : 37237, "reddedildi");
            else if (status == -2)
                m_progress.achievementResult = ResultText(start ? 37240 : 37238, "reddedildi");
            else
                m_progress.achievementResult = std::format("süreli başarım reddedildi ({})", status);
            if (status == 1)
                m_progress.achievementQueue.push_back(id);
            break;
        }
        case 5:
        case 8:
        {
            const uint16 id = r.get<uint16>();
            m_progress.achievementResult = ResultText(37241, "süreli başarım bitti");
            m_progress.achievementQueue.push_back(id);
            break;
        }
        case 16:
        case 17:
        {
            r.get<uint16>();
            const uint16 title = r.get<uint16>();
            const int16 status = r.get<int16>();
            if (status == 1)
            {
                (sub == 16 ? m_state.coverTitle : m_state.abilityTitle) = title;
                if (sub == 16)
                    m_world.coverTitle = -1;
                m_progress.titleResult = ResultText(6651, "unvan değişti");
            }
            else if (status == -5 && r.remaining() >= 2)
                m_progress.titleResult = WithSeconds(ResultText(30702, "bekleme süresi: %d sn"), r.get<int16>());
            else
                m_progress.titleResult = ResultText(6652, "unvan değiştirilemedi");
            break;
        }
        case 18:
        case 19:
        {
            const int16 status = r.get<int16>();
            if (status == 1)
            {
                (sub == 18 ? m_state.coverTitle : m_state.abilityTitle) = 0;
                if (sub == 18)
                    m_world.coverTitle = -1;
                m_progress.titleResult = ResultText(6651, "unvan kaldırıldı");
            }
            else if (status == -1 && r.remaining() >= 2)
                m_progress.titleResult = WithSeconds(ResultText(30702, "bekleme süresi: %d sn"), r.get<int16>());
            else
                m_progress.titleResult = ResultText(6652, "unvan kaldırılamadı");
            break;
        }
        default:
            return; // 9: süreli sayaçlar (gösterilmiyor)
        }
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Başarım paketi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

void PlayerCharacter::RecvKnights(Packet& packet)
{
    PacketReader r(packet);
    try
    {
        if (r.get<uint8>() != kClanSymbol)
            return;
        const uint16 status = r.get<uint16>();
        const int16 requested = m_progress.markInFlight;
        m_progress.markInFlight = 0;
        if (status == 0)
            return; // simge yok / reddedildi; deneme sayısı TickProgress'te sınırlanır
        r.get<uint16>();
        const int16 clan = r.get<int16>();
        const int16 version = r.get<int16>();
        const int16 length = r.get<int16>();
        if (length < 0 || size_t(length) != r.remaining())
            throw std::runtime_error("Geçersiz klan simgesi uzunluğu");
        if (clan <= 0 || (requested && clan != requested))
            return;
        if (m_progress.clanMarks.size() >= kMarkCache && !m_progress.clanMarks.contains(clan))
            m_progress.clanMarks.erase(m_progress.clanMarks.begin());
        m_progress.clanMarks[clan] = {version, r.string(size_t(length))};
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Klan paketi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

// ------------------------------------------------------------------------------------------------
// Tick: başarım istekleri, klan simgeleri, otomatik dönüşüm
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::TickProgress(int64_t now)
{
    const auto& data = GameData::Get();
    if (!m_state.isKo1298)
    {
        // Envanter / Noah / seviye değiştiren paketlerden sonra eşya görevleri yeniden denetlenir
        if (m_progress.completionDirty)
        {
            m_progress.completionDirty = false;
            QueueCompletedQuests(0);
        }
        if (!m_progress.replies.empty() || m_progress.progressReplyPending)
            FlushQuestReplies(now);
    }
    // NPC yanıt vermedi: bekleyen konuşma bırakılır
    if (m_progress.dialog.pending && !m_progress.dialog.open && m_npc.kind == "talk" && !m_npc.waiting && !IsMoving())
    {
        m_progress.dialog.pending = false;
        ++m_world.revision;
    }
    // WIZ_USER_ACHIEVE (0x98) yalnızca USKO'da vardır; 1298 sunucusu bilinmeyen opcode'da bağlantıyı keser
    if (!m_state.isKo1298 && !m_progress.achievementsRequested && m_state.loaded && m_world.positionKnown)
    {
        if (!m_progress.lastAchievementBatch)
            m_progress.lastAchievementBatch = now + kAchievementStartDelayMs;
        else if (now >= m_progress.lastAchievementBatch)
        {
            m_progress.achievementsRequested = true;
            m_progress.achievementQueue.insert(m_progress.achievementQueue.end(), data.achievementIds.begin(), data.achievementIds.end());
            if (!BlockedSummaryZone(m_world.zone))
            {
                Packet p(WIZ_USER_ACHIEVE);
                p << uint8(4);
                SendGame(p);
            }
        }
    }
    if (!m_state.isKo1298 && !m_progress.achievementQueue.empty() && now - m_progress.lastAchievementBatch >= kAchievementBatchMs)
    {
        m_progress.lastAchievementBatch = now;
        const size_t n = std::min<size_t>(32, m_progress.achievementQueue.size());
        Packet p(WIZ_USER_ACHIEVE);
        p << uint8(3) << uint16(n);
        for (size_t i = 0; i < n; ++i)
        {
            p << m_progress.achievementQueue.front();
            m_progress.achievementQueue.pop_front();
        }
        SendGame(p);
    }

    // Klan simgeleri: kendi klanı ve çevredeki oyuncuların klanları, (klan, sürüm) başına en fazla 3 deneme
    if (m_progress.markInFlight && now - m_progress.markSentAt >= kMarkTimeoutMs)
        m_progress.markInFlight = 0;
    if (!m_progress.markInFlight)
    {
        auto wanted = [&](int16 clan, int16 version) {
            if (clan <= 0 || version <= 0)
                return false;
            const auto mark = m_progress.clanMarks.find(clan);
            if (mark != m_progress.clanMarks.end() && mark->second.version == version)
                return false;
            return m_progress.markAttempts[MarkKey(clan, version)] < kMarkAttempts;
        };
        int16 clan = 0, version = 0;
        if (wanted(m_state.clanId, m_state.clanMarkVersion))
            clan = m_state.clanId, version = m_state.clanMarkVersion;
        else
            for (const auto& [id, user] : m_world.users)
                if (wanted(user.clanId, user.clanMarkVersion))
                {
                    clan = user.clanId, version = user.clanMarkVersion;
                    break;
                }
        if (clan)
        {
            ++m_progress.markAttempts[MarkKey(clan, version)];
            m_progress.markInFlight = clan;
            m_progress.markInFlightVersion = version;
            m_progress.markSentAt = now;
            Packet p(WIZ_KNIGHTS_PROCESS);
            p << kClanSymbol << clan;
            SendGame(p);
        }
    }

    // Otomatik dönüşüm: dönüşüm bitince seçili kaydı yeniden kullanır (art arda 3 başarısızlıkta kapanır)
    if (m_progress.autoTransform && !m_world.transformSkill && !m_world.dead && !m_combat.castingSkill && !IsMoving() &&
        now - m_progress.transformTriedAt >= kTransformRetryMs)
    {
        m_progress.transformTriedAt = now;
        const std::string error = UseTransform(m_progress.autoTransform);
        if (error.empty())
            m_progress.transformFailures = 0;
        else if (++m_progress.transformFailures >= kTransformFailures)
        {
            m_progress.autoTransform = 0;
            m_progress.transformResult = "otomatik dönüşüm kapandı: " + error;
            ++m_world.revision;
        }
    }
}

// ------------------------------------------------------------------------------------------------
// JSON
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ProgressJson() const
{
    nlohmann::json out = ProgressBoardJson();
    out.update(DialogJson());
    return out;
}

nlohmann::json PlayerCharacter::ProgressBoardJson() const
{
    auto quests = nlohmann::json::array();
    for (const auto& [id, q] : m_progress.quests)
        quests.push_back({{"id", id}, {"status", q.status}, {"counters", q.counters}, {"complete", q.complete}});
    auto achievements = nlohmann::json::object();
    for (const auto& [id, a] : m_progress.achievements)
        achievements[std::to_string(id)] = {a.status, a.counter0, a.counter1};
    auto marks = nlohmann::json::array();
    for (const auto& [clan, mark] : m_progress.clanMarks)
        marks.push_back({{"clanId", clan}, {"version", mark.version}});
    const int cover = m_world.coverTitle >= 0 ? m_world.coverTitle : m_state.coverTitle;
    return {{"progress", {
        {"quests", std::move(quests)},
        {"questsKnown", m_progress.questsKnown},
        {"questResult", m_progress.questResult},
        {"achievements", std::move(achievements)},
        {"achievementsPending", m_progress.achievementQueue.size()},
        {"summary", m_progress.summaryKnown ? nlohmann::json{{"counters", m_progress.summaryCounters},
            {"recent", m_progress.recentAchievements}, {"categories", m_progress.categoryCounts}} : nlohmann::json(nullptr)},
        {"achievementResult", m_progress.achievementResult},
        {"titles", {{"cover", cover}, {"ability", m_state.abilityTitle}}},
        {"titleResult", m_progress.titleResult},
        {"clan", {{"id", m_state.clanId}, {"name", Cp1254ToUtf8(m_state.clan)}, {"markVersion", m_state.clanMarkVersion}}},
        {"clanMarks", std::move(marks)},
        {"transform", {{"auto", m_progress.autoTransform}, {"result", m_progress.transformResult}}},
        {"questResultSeq", m_progress.questResultSeq},
    }}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

namespace
{
uint16 QuestIdArg(const nlohmann::json& args)
{
    const int id = args.value("questId", 0);
    if (id <= 0 || id > 65535)
        throw std::runtime_error("Görev kimliği gerekli");
    return uint16(id);
}

uint16 AchievementIdArg(const nlohmann::json& args)
{
    const int id = args.value("id", 0);
    if (id <= 0 || id > 65535)
        throw std::runtime_error("Başarım kimliği gerekli");
    return uint16(id);
}
} // namespace

// Görevin geçerli durumuna, sınıf ailesine ve ulusa uyan ilk Quest_Helper satırı (eski ManagerApp questHelper)
uint32 PlayerCharacter::QuestHelperFor(uint16 questId, uint8 status) const
{
    const int family = ClassFamily(m_state.classId);
    for (const auto& row : GameData::Get().questHelpers)
    {
        if (row.questId != questId || row.status != status)
            continue;
        if (row.classKey != family && row.classKey != 5)
            continue;
        if (row.nation != m_state.nation && row.nation != 3)
            continue;
        return row.id;
    }
    return 0;
}

nlohmann::json PlayerCharacter::SendQuestRequest(uint8 sub, const nlohmann::json& args, std::initializer_list<uint8> allowed)
{
    if (m_world.isKo1298)
        throw std::runtime_error("1298 sunucularında görev işlemleri NPC diyaloğu üzerinden yapılır");
    const uint16 questId = QuestIdArg(args);
    const auto quest = m_progress.quests.find(questId);
    if (quest == m_progress.quests.end())
        throw std::runtime_error("Görev listede yok");
    if (std::find(allowed.begin(), allowed.end(), quest->second.status) == allowed.end())
        throw std::runtime_error("Görevin durumu bu işleme uygun değil");
    const uint32 helper = QuestHelperFor(questId, quest->second.status);
    if (!helper)
        throw std::runtime_error("Quest_Helper'da bu sınıf/ulus için satır yok");
    Packet p(WIZ_QUEST);
    p << sub << helper;
    SendGame(p);
    m_progress.questResult.clear();
    ++m_world.revision;
    return {{"sent", true}, {"helperId", helper}};
}

nlohmann::json PlayerCharacter::ActionQuestComplete(const nlohmann::json& args)
{
    return SendQuestRequest(4, args, {1, 3});
}

nlohmann::json PlayerCharacter::ActionQuestCancel(const nlohmann::json& args)
{
    return SendQuestRequest(5, args, {1, 3});
}

nlohmann::json PlayerCharacter::ActionAchievementRefresh(const nlohmann::json&)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Başarım sistemi 1298 sunucularında desteklenmiyor");
    m_progress.achievementQueue.clear();
    const auto& ids = GameData::Get().achievementIds;
    m_progress.achievementQueue.insert(m_progress.achievementQueue.end(), ids.begin(), ids.end());
    m_progress.achievementsRequested = true;
    if (!BlockedSummaryZone(m_world.zone))
    {
        Packet p(WIZ_USER_ACHIEVE);
        p << uint8(4);
        SendGame(p);
    }
    return {{"queued", ids.size()}};
}

nlohmann::json PlayerCharacter::ActionAchievementClaim(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Başarım sistemi 1298 sunucularında desteklenmiyor");
    const uint16 id = AchievementIdArg(args);
    const auto it = m_progress.achievements.find(id);
    if (it == m_progress.achievements.end() || it->second.status != 4)
        throw std::runtime_error("Başarımın ödülü alınabilir durumda değil");
    Packet p(WIZ_USER_ACHIEVE);
    p << uint8(2) << id;
    SendGame(p);
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionAchievementTimed(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Başarım sistemi 1298 sunucularında desteklenmiyor");
    const uint16 id = AchievementIdArg(args);
    const bool start = args.value("start", true);
    Packet p(WIZ_USER_ACHIEVE);
    p << uint8(start ? 6 : 7) << id;
    SendGame(p);
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionTitleSet(const nlohmann::json& args)
{
    if (m_world.isKo1298)
        throw std::runtime_error("Unvan sistemi 1298 sunucularında desteklenmiyor");
    const bool ability = args.value("kind", std::string("cover")) == "ability";
    const int title = args.value("titleId", 0);
    if (title <= 0)
    {
        Packet p(WIZ_USER_ACHIEVE);
        p << uint8(ability ? 19 : 18);
        SendGame(p);
        return {{"sent", true}};
    }
    const auto& titles = GameData::Get().titleAchievements;
    const auto it = titles.find(uint32(title));
    if (it == titles.end())
        throw std::runtime_error("Unvan Data.db'de yok");
    const auto achievement = m_progress.achievements.find(it->second);
    if (achievement == m_progress.achievements.end() || achievement->second.status <= 3)
        throw std::runtime_error("Unvanın başarımı tamamlanmamış");
    Packet p(WIZ_USER_ACHIEVE);
    p << uint8(ability ? 17 : 16) << it->second << uint16(title);
    SendGame(p);
    return {{"sent", true}};
}

std::string PlayerCharacter::UseTransform(uint32 recordId)
{
    const auto& rows = GameData::Get(m_world.isKo1298).disguises;
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const DisguiseRow& r) { return r.id == recordId; });
    if (row == rows.end())
        return "Dönüşüm kaydı Data.db'de yok";
    if (m_state.level < row->level)
        return std::format("Seviye yetersiz ({} gerekli)", row->level);
    auto has = [&](const auto& list) {
        return std::any_of(list.begin(), list.end(), [&](const ItemSlot& s) { return s.id == row->itemId && s.count > 0; });
    };
    if (!has(m_state.inventory) && !has(m_state.equipment))
    {
        const ItemBasicRow* item = GameData::Get(m_world.isKo1298).FindItemBasic(row->itemId);
        return "Dönüşüm eşyası yok" + (item ? " (" + item->name + ")" : std::string());
    }
    return CastSkill(row->skillId, int32(m_world.selfId));
}

nlohmann::json PlayerCharacter::ActionTransform(const nlohmann::json& args)
{
    const uint32 id = args.value("id", 0u);
    const std::string error = UseTransform(id);
    m_progress.transformResult = error.empty() ? "dönüşüm istendi" : error;
    ++m_world.revision;
    if (!error.empty())
        throw std::runtime_error(error);
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionTransformAuto(const nlohmann::json& args)
{
    const uint32 id = args.value("id", 0u);
    if (id)
    {
        const auto& rows = GameData::Get(m_world.isKo1298).disguises;
        if (std::none_of(rows.begin(), rows.end(), [&](const DisguiseRow& r) { return r.id == id; }))
            throw std::runtime_error("Dönüşüm kaydı Data.db'de yok");
    }
    m_progress.autoTransform = id;
    m_progress.transformFailures = 0;
    m_progress.transformTriedAt = 0;
    m_progress.transformResult = id ? "otomatik dönüşüm açık" : "otomatik dönüşüm kapalı";
    ++m_world.revision;
    return {{"auto", id}};
}

nlohmann::json PlayerCharacter::ActionClanMark(const nlohmann::json& args)
{
    const int clan = args.value("clanId", 0);
    const auto it = m_progress.clanMarks.find(int16(clan));
    if (clan <= 0 || it == m_progress.clanMarks.end())
        throw std::runtime_error("Klan simgesi henüz alınmadı");
    return {{"clanId", clan}, {"version", it->second.version},
        {"data", Base64Encode(it->second.data.data(), it->second.data.size())}};
}
