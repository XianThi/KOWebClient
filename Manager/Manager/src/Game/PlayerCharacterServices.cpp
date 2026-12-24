// ============================================================================
//  Loot ve NPC hizmetleri. Loot: en yakın uygun kutuya yürü, aç, kurala uyan eşyaları tek tek al.
//  Hizmet gezisi: eşik aşılınca (boş yer, dayanıklılık, ikmal) NPC'lere sırayla git; satış -> tamir -> alış -> banka,
//  bitince farm noktasına dön. Her istek tek tek gönderilir ve sunucu onayı gelmeden envanter değiştirilmez.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include <sstream>
#include "Core/Logger.h"
#include "Game/ItemCatalog.h"
#include "Game/PacketReader.h"

#include <cmath>
#include <format>

namespace
{
constexpr int64_t kRequestTimeoutMs = 8000;
constexpr int64_t kBankDirectMs = 2500;   // banka: Inn menüsü bu sürede gelmezse depo doğrudan istenir
constexpr float kLootRange = 3.f;      // kutuyu açmak / almak için en fazla uzaklık
constexpr float kNpcRange = 9.f;       // NPC ile etkileşim (istemci üst sınırı 9.5)
constexpr float kNpcApproach = 3.f;    // NPC'nin bu kadar önüne yürünür
constexpr int kMaxTripFailures = 3;
constexpr uint16 kBankStack = 9999; // yığılan eşyada hedef + yatırılan en fazla
constexpr size_t kBankPageSlots = 24;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

// a'dan b'ye giderken b'nin `gap` metre önündeki nokta
Position Short(const Position& from, const Position& to, float gap)
{
    const float d = Flat(from, to);
    if (d <= gap)
        return to;
    const float t = (d - gap) / d;
    return {from.x + (to.x - from.x) * t, to.y, from.z + (to.z - from.z) * t};
}

int FreeSlots(const CharacterState& s)
{
    return int(std::count_if(s.inventory.begin(), s.inventory.end(), [](const ItemSlot& i) { return i.id == 0; }));
}

// Kiralık / süreli / kilitli eşyalar satılmaz, bankaya konmaz, silinmez
bool Movable(const ItemSlot& i)
{
    return i.id && i.flag == 0 && i.expiration == 0;
}

int ItemCount(const CharacterState& s, uint32 itemId)
{
    int total = 0;
    for (const auto& i : s.inventory)
        if (i.id == itemId)
            total += std::max<int>(1, i.count);
    return total;
}

int MinDurabilityPercent(const CharacterState& s)
{
    int lowest = 100;
    for (const auto& e : s.equipment)
    {
        if (!e.id)
            continue;
        const ItemMeta meta = LookupItem(e.id, s.isKo1298);
        if (meta.known && meta.maxDurability > 1 && !meta.stackable)
            lowest = std::min(lowest, int(100LL * std::max<int>(0, e.durability) / meta.maxDurability));
    }
    return lowest;
}
} // namespace

void PlayerCharacter::RefreshInfo()
{
    UpdateInfo([this](CharacterInfo& info) { m_state.Fill(info); });
}

// ------------------------------------------------------------------------------------------------
// Loot
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvLoot(Packet& packet)
{
    if (packet.GetOpcode() == WIZ_ITEM_REMOVE)
    {
        // Silme onayı: [durum u8] 1 başarılı
        const uint8 status = packet.size() ? packet.contents()[0] : 0;
        if (m_lootRun.deleteItem && status == 1 && m_state.inventory[m_lootRun.deleteSlot].id == m_lootRun.deleteItem)
        {
            m_state.inventory[m_lootRun.deleteSlot] = {};
            RefreshInfo();
        }
        m_lootRun.deleteItem = 0;
        return;
    }
    LootEvent event;
    std::string error;
    const int64_t now = SteadyMs();
    const auto totalsBefore = packet.GetOpcode() == WIZ_ITEM_GET ? InventoryTotals() : std::unordered_map<uint32, int64_t>{};
    const uint32 coinsBefore = m_state.coins;
    if (!m_loot.Apply(packet, m_world, m_state, now, event, &error))
    {
        if (!error.empty())
            LOG_WARN("[{}] 0x{:02X} loot paketi okunamadı: {} ({})", GetName(), packet.GetOpcode(), error, packet.ToHex());
        return;
    }
    using Kind = LootEvent::Kind;
    if (event.kind == Kind::Taken)
    {
        m_lootRun.lastTakeAt = now;
        PushItemGains(totalsBefore);
        if (m_state.coins > coinsBefore)
            PushScene("coins", int32(m_world.selfId), 0, int64_t(m_state.coins) - coinsBefore);
        if (event.bundleId)
        {
            auto it = m_loot.Bundles().find(event.bundleId);
            if (it == m_loot.Bundles().end() || it->second.slotsLeft == 0)
            {
                if (m_peerLoot.retire)
                    m_peerLoot.retire(m_world.zone, event.bundleId);
                QueuePartyLoot("@KOL1", event.bundleId);
            }
        }
        RefreshInfo();
    }
    else if (event.kind == Kind::Opened)
    {
        m_lootRun.openedAt = now;
        // Kutu açıldı ama içi boşsa (başkası/parti üyesi almış) anında emekliye ayır, bir daha dokunma!
        auto it = m_loot.Bundles().find(event.bundleId);
        if (it != m_loot.Bundles().end() && it->second.slotsLeft == 0)
        {
            m_loot.Retire(event.bundleId);
            if (m_peerLoot.retire)
                m_peerLoot.retire(m_world.zone, event.bundleId);
            QueuePartyLoot("@KOL1", event.bundleId);
            if (m_lootRun.bundle == event.bundleId)
                m_lootRun.bundle = 0;
        }
    }
    // 1298: Parti üyesi herhangi bir kutudan eşya aldıysa (0x26 result=3/4) — kendi açık kutumuz dahil — güncelle/boşaldıysa hemen bırak!
    if (m_world.isKo1298 && event.kind == Kind::TakeFailed && (event.status == 3 || event.status == 4) && event.bundleId)
    {
        const bool emptyNow = (event.itemId == 0) || m_loot.RemoveItem(event.bundleId, event.itemId);
        if (emptyNow)
        {
            m_loot.Retire(event.bundleId);
            if (m_peerLoot.retire)
                m_peerLoot.retire(m_world.zone, event.bundleId);
            if (m_lootRun.bundle == event.bundleId)
            {
                if (m_motion.owner == "loot")
                    StopMoving(true, "kutu parti üyesi tarafından alındı");
                m_lootRun.bundle = 0;
                m_lootRun.waiting = false;
            }
        }
    }
    if (!m_lootRun.waiting)
        return;
    // Bekleyen isteğe ait yanıt
    if (event.bundleId && event.bundleId != m_lootRun.bundle)
        return;
    m_lootRun.waiting = false;
    if (event.kind == Kind::OpenFailed)
    {
        if (m_world.isKo1298 && event.status == 6)
        {
            // OPEN_TOO_FAST: 2 sn soğuma sonrası tekrar denenebilir
            m_lootRun.cooldownUntil = now + 2000;
            m_loot.Failed(m_lootRun.bundle, now, 2000);
        }
        else
        {
            // Boş / kaybolmuş / başkasına ait kutu: ASLA tekrar açmayı deneme (ban koruması)!
            const uint32 deadId = m_lootRun.bundle;
            m_loot.Retire(deadId);
            if (m_peerLoot.retire)
                m_peerLoot.retire(m_world.zone, deadId);
            QueuePartyLoot("@KOL1", deadId);
            m_lootRun.bundle = 0;
        }
    }
    else if (event.kind == Kind::TakeFailed)
    {
        const uint32 deadId = m_lootRun.bundle;
        m_loot.Retire(deadId); // alınamayan kutu yeniden denenmez (başkasının / boş / kilitli / çanta dolu)
        if (m_peerLoot.retire && event.status != 7) // 7 = sadece bizim çanta dolu, başkası alabilir
            m_peerLoot.retire(m_world.zone, deadId);
        else if (m_peerLoot.release)
            m_peerLoot.release(m_world.zone, deadId, m_world.selfId);
        m_lootRun.bundle = 0;
    }
}

void PlayerCharacter::TickLoot(int64_t now)
{
    m_loot.Expire(now);
    if (m_lootRun.waiting && now > m_lootRun.waitUntil)
    {
        m_lootRun.waiting = false;
        m_loot.Failed(m_lootRun.bundle, now, 2000);
    }
    TickPartyLoot(now);
    // Oto kutu asistana bağlıdır: Aktif (destek işleri) ya da bot (saldırı) çalışırken toplanır
    const bool lootOn = m_lootSettings.enabled && (m_assistant.Active() || m_assistant.Running());
    const bool tradeBusy = m_trade.phase == "waiting_agree" || m_trade.phase == "incoming" || m_trade.phase == "open" || m_trade.phase == "decided";
    const bool busyOther = m_gameClock.townDueAt != 0 || tradeBusy || m_npc.open || m_npc.waiting;
    if (!lootOn || m_world.dead || m_trip.active || m_combat.castingSkill || m_lootRun.waiting || m_captcha.active || busyOther)
    {
        if (!lootOn || m_world.dead)
        {
            if (m_lootRun.bundle && !m_world.dead && m_motion.owner == "loot")
                StopMoving(true, "loot kapandı");
            m_lootRun.bundle = 0;
            m_lootRun.status = m_lootSettings.enabled && !lootOn ? "asistan Pasif ve bot durdu" : "";
        }
        return;
    }
    // KS modu: asistan bir hedefle uğraşırken kutulara gidilmez (boşta toplanır)
    if (m_assistant.Profile().attack.ksMode && m_assistant.Engaged())
    {
        if (m_lootRun.bundle && m_motion.owner == "loot")
            StopMoving(true, "KS modu");
        if (m_lootRun.bundle)
            QueuePartyLoot("@KOR1", m_lootRun.bundle);
        m_lootRun.bundle = 0;
        m_lootRun.status = "KS: savaş bitince";
        return;
    }
    // Re-Loot: denemesi tükenmiş kutu sayısı eşiği aşınca hepsi yeniden denenir
    if (m_lootSettings.reLoot && now >= m_lootRun.nextReLootAt)
    {
        m_lootRun.nextReLootAt = now + 5000;
        int exhausted = 0;
        for (const auto& [id, b] : m_loot.Bundles())
            exhausted += b.slotsLeft && b.attempts >= LootTracker::kMaxAttempts;
        if (exhausted > m_lootSettings.reLootThreshold)
        {
            for (auto& [id, b] : m_loot.Bundles())
                if (b.attempts >= LootTracker::kMaxAttempts && (now - b.seenAt) < 35000)
                    b.attempts = 0, b.retryAt = 0, b.opened = false;
            LOG_INFO("[{}] Re-Loot: {} kutu yeniden deneniyor", GetName(), exhausted);
        }
    }

    // "delete" kurallı eşyalar boştayken tek tek silinir
    if (!m_lootRun.bundle && !m_lootRun.deleteItem && now >= m_lootRun.nextDeleteAt)
        for (size_t slot = 0; slot < m_state.inventory.size(); ++slot)
        {
            const auto& item = m_state.inventory[slot];
            if (Movable(item) && m_lootSettings.Disposition(item.id, m_world.isKo1298) == "delete")
            {
                m_lootRun.deleteItem = item.id;
                m_lootRun.deleteSlot = uint8(slot);
                m_lootRun.nextDeleteAt = now + 1000;
                SendGame(MakeItemRemovePacket(uint8(slot), item.id, m_world.isKo1298));
                break;
            }
        }

    // Kutu seçimi: açık kutu bitene kadar, yoksa en yakın uygun kutu
    auto& bundles = m_loot.Bundles();
    if (m_lootRun.bundle && m_peerLoot.isRetired && m_peerLoot.isRetired(m_world.zone, m_lootRun.bundle))
    {
        if (m_motion.owner == "loot")
            StopMoving(true, "kutu başka karakterce alındı");
        m_loot.Retire(m_lootRun.bundle);
        m_lootRun.bundle = 0;
    }
    auto current = bundles.find(m_lootRun.bundle);
    if (current == bundles.end())
    {
        m_lootRun.bundle = 0;
        std::vector<std::pair<float, uint32>> candidates;
        for (auto& [id, b] : bundles)
        {
            if (!b.slotsLeft || b.attempts >= LootTracker::kMaxAttempts || b.retryAt > now)
                continue;
            if (m_peerLoot.isRetired && m_peerLoot.isRetired(m_world.zone, id))
                continue; // aynı Manager'daki başka karakter bu kutuyu zaten bitirdi/boş buldu
            if (m_lootSettings.farmAreaOnly && m_assistant.Running() && !m_assistant.InFarmArea(b.pos))
                continue;
            if (m_lootSettings.partySync)
                if (auto c = m_partyLoot.claims.find(id); c != m_partyLoot.claims.end() && c->second.owner != m_world.selfId && c->second.until > now)
                    continue; // başka parti üyesi gidiyor
            const float d = Flat(b.pos, m_world.pos);
            if (d <= m_lootSettings.radius)
                candidates.emplace_back(d, id);
        }
        std::sort(candidates.begin(), candidates.end());
        for (const auto& [d, id] : candidates)
        {
            // Aynı Manager'da atomik 0ms kilit: iki karakter aynı kutuya asla yönlenemez
            if (m_peerLoot.tryClaim && !m_peerLoot.tryClaim(m_world.zone, id, m_world.selfId))
                continue;
            m_lootRun.bundle = id;
            break;
        }
        current = bundles.find(m_lootRun.bundle);
        if (current == bundles.end())
        {
            m_lootRun.status.clear();
            return;
        }
        QueuePartyLoot("@KOC1", m_lootRun.bundle);
    }
    else if (m_partyLoot.own == m_lootRun.bundle && now >= m_partyLoot.renewAt)
        QueuePartyLoot("@KOC1", m_lootRun.bundle); // 4 sn'de bir yenilenir
    LootBundle& bundle = current->second;

    if (now < m_lootRun.cooldownUntil)
        return;
    const float distance = Flat(bundle.pos, m_world.pos);
    if (distance > kLootRange - 0.2f)
    {
        if (m_lootRun.walkBundle != bundle.id)
        {
            m_lootRun.walkBundle = bundle.id;
            m_lootRun.walkStartedAt = now;
        }
        else if (now - m_lootRun.walkStartedAt > 5000)
        {
            // 5 sn içinde ulaşılamayan kutuyu bırak (engel / takılma koruması)
            if (IsMoving() && m_motion.owner == "loot")
                StopMoving(true, "loot takılma");
            QueuePartyLoot("@KOR1", bundle.id);
            if (m_peerLoot.release)
                m_peerLoot.release(m_world.zone, bundle.id, m_world.selfId);
            m_loot.Failed(bundle.id, now, 15000);
            m_lootRun.bundle = 0;
            m_lootRun.walkBundle = 0;
            return;
        }
        if (!IsMoving() || m_motion.owner != "loot")
        {
            m_lootRun.status = "kutuya gidiyor";
            const uint32 id = bundle.id;
            MoveTo(Short(m_world.pos, bundle.pos, 1.f), "loot", [this, id](bool arrived, const std::string& reason) {
                if (arrived)
                    m_lootRun.settleUntil = SteadyMs() + 250;
                else if (reason.rfind("NAV_", 0) == 0)
                    m_loot.Failed(id, SteadyMs(), 5000);
            });
        }
        return;
    }
    m_lootRun.walkBundle = 0;
    if (IsMoving())
    {
        StopMoving(true, "loot");
        m_lootRun.settleUntil = now + 250;
        return;
    }
    if (now < m_lootRun.settleUntil)
        return;

    const int64_t jitter = int64_t((bundle.id * 2654435761u ^ uint32(now / 1000)) % 140u);
    if (!bundle.opened)
    {
        if (m_world.isKo1298 && now - m_lootRun.lastOpenAt < 660 + jitter)
            return; // 1298: iki 0x24 arası 660-800ms doğal aralık
        m_lootRun.status = "kutu açılıyor";
        m_lootRun.lastOpenAt = now;
        SendGame(MakeBundleOpenPacket(bundle.id));
        m_lootRun.waiting = true;
        m_lootRun.waitUntil = now + kRequestTimeoutMs;
        return;
    }
    if (m_world.isKo1298 && (now - m_lootRun.openedAt < 280 + jitter || now - m_lootRun.lastTakeAt < 240 + (jitter / 2)))
        return; // 1298: açılıştan ilk eşyaya 280-420ms, eşyalar arası 240-310ms doğal aralık
    const bool roomFree = FreeSlots(m_state) > 0;
    for (size_t slot = 0; slot < bundle.items.size(); ++slot)
    {
        const auto& item = bundle.items[slot];
        if (!item.id || !m_lootSettings.WantsPickup(item.id, m_world.isKo1298))
            continue;
        // Noah dışındaki eşya için boş yer veya aynı yığında yer gerekir
        const bool stack = std::any_of(m_state.inventory.begin(), m_state.inventory.end(),
            [&](const ItemSlot& s) { return s.id == item.id && LookupItem(item.id, m_world.isKo1298).stackable && s.count + item.count <= 32767; });
        if (item.id != kCoinItem && !roomFree && !stack)
            continue;
        m_lootRun.status = "eşya alıyor";
        SendGame(MakeLootTakePacket(bundle.id, item.id, uint16(slot), m_world.isKo1298));
        m_lootRun.waiting = true;
        m_lootRun.waitUntil = now + kRequestTimeoutMs;
        return;
    }
    // İstenen eşya kalmadı
    QueuePartyLoot("@KOL1", bundle.id);
    m_loot.Retire(bundle.id);
    m_lootRun.bundle = 0;
    m_lootRun.status.clear();
    ++m_world.revision;
}

// ------------------------------------------------------------------------------------------------
// Parti loot senkronu (eski NativeLootPartySync): "@KOC1 bölge harita kutu aktör x z" (x, z onda bir metre)
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::QueuePartyLoot(const char* kind, uint32 bundleId)
{
    if (!m_lootSettings.partySync || !m_social.InParty() || !bundleId)
        return;
    const auto it = m_loot.Bundles().find(bundleId);
    if (it == m_loot.Bundles().end())
        return;
    const LootBundle& b = it->second;
    const std::string text = std::format("{} {} {} {} {} {} {}", kind, m_world.zone, m_world.zone * 10, b.id, b.actorId,
        int(std::lround(b.pos.x * 10)), int(std::lround(b.pos.z * 10)));
    const std::string tag(kind);
    const int64_t now = SteadyMs();
    if (tag == "@KOC1")
    {
        // Önceki sahiplenme bırakılır; sahiplenme sıranın başına geçer
        if (m_partyLoot.own && m_partyLoot.own != bundleId)
            QueuePartyLoot("@KOR1", m_partyLoot.own);
        m_partyLoot.own = bundleId;
        m_partyLoot.renewAt = now + 4000;
        m_partyLoot.claims[bundleId] = {m_world.selfId, now + 12000};
        m_partyLoot.out.push_front(text);
    }
    else
    {
        if (m_partyLoot.own == bundleId)
            m_partyLoot.own = 0;
        m_partyLoot.claims.erase(bundleId);
        m_partyLoot.out.push_back(text);
    }
    while (m_partyLoot.out.size() > 64)
        m_partyLoot.out.pop_back();
}

void PlayerCharacter::TickPartyLoot(int64_t now)
{
    if (!m_lootSettings.partySync || !m_social.InParty())
    {
        m_partyLoot.out.clear();
        m_partyLoot.own = 0;
        return;
    }
    std::erase_if(m_partyLoot.claims, [&](const auto& c) { return c.second.until <= now; });
    if (m_partyLoot.out.empty() || now < m_partyLoot.nextSendAt || m_world.dead)
        return;
    m_partyLoot.nextSendAt = now + 1500;
    const std::string text = m_partyLoot.out.front();
    m_partyLoot.out.pop_front();
    try
    {
        SendGame(MakeChatPacket(3, text));
        ++m_partyLoot.sent;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Parti loot mesajı gönderilemedi: {}", GetName(), ex.what());
    }
}

bool PlayerCharacter::OnPartyLootChat(uint32 senderId, const std::string& text)
{
    if (text.size() > 120)
        return false;
    std::istringstream in(text);
    std::string tag, tail;
    long long zone = 0, map = 0, id = 0, actor = 0, x = 0, z = 0;
    if (!(in >> tag >> zone >> map >> id >> actor >> x >> z) || (in >> tail) || (tag != "@KOC1" && tag != "@KOL1" && tag != "@KOR1"))
        return false;
    if (!m_lootSettings.partySync || zone != m_world.zone || map != m_world.zone * 10 || id <= 0 || id > UINT32_MAX || senderId == m_world.selfId)
        return true; // biçim doğru: komut olarak ele alınmaz
    const uint32 bundle = uint32(id);
    const int64_t now = SteadyMs();
    ++m_partyLoot.received;
    if (tag == "@KOR1")
    {
        if (auto c = m_partyLoot.claims.find(bundle); c != m_partyLoot.claims.end() && c->second.owner == senderId)
            m_partyLoot.claims.erase(c);
    }
    else if (tag == "@KOL1")
    {
        // Kutu başka üyede bitti
        m_partyLoot.claims.erase(bundle);
        if (m_lootRun.bundle == bundle && !m_lootRun.waiting)
        {
            if (m_motion.owner == "loot")
                StopMoving(true, "kutu üyede bitti");
            m_lootRun.bundle = 0;
        }
        if (m_partyLoot.own == bundle)
            m_partyLoot.own = 0;
        m_loot.Retire(bundle);
    }
    else
    {
        // Aynı kutuya iki üye: küçük kimlikli üye kazanır
        if (m_partyLoot.own == bundle && m_world.selfId < senderId)
            return true;
        m_partyLoot.claims[bundle] = {senderId, now + 12000};
        if (m_partyLoot.own == bundle)
        {
            m_partyLoot.own = 0;
            if (m_lootRun.bundle == bundle && !m_lootRun.waiting)
            {
                if (m_motion.owner == "loot")
                    StopMoving(true, "kutuya üye gidiyor");
                m_lootRun.bundle = 0;
            }
        }
    }
    ++m_world.revision;
    return true;
}

nlohmann::json PlayerCharacter::ActionLootReLoot(const nlohmann::json&)
{
    int count = 0;
    for (auto& [id, b] : m_loot.Bundles())
        if (b.slotsLeft && (b.attempts || b.retryAt))
        {
            b.attempts = 0;
            b.retryAt = 0;
            b.opened = false;
            ++count;
        }
    ++m_world.revision;
    return {{"bundles", count}};
}

// ------------------------------------------------------------------------------------------------
// Hizmet gezisi
// ------------------------------------------------------------------------------------------------

bool PlayerCharacter::StartTrip(std::vector<std::string> legs, const std::string& reason)
{
    if (legs.empty() || m_trip.active)
        return false;
    if (m_lootRun.bundle && m_peerLoot.release)
        m_peerLoot.release(m_world.zone, m_lootRun.bundle, m_world.selfId);
    m_lootRun.bundle = 0;
    m_lootRun.waiting = false;
    m_lootRun.walkBundle = 0;
    m_lootRun.status.clear();
    m_trip = {};
    m_trip.active = true;
    m_publicTripActive.store(true);
    m_trip.legs = std::move(legs);
    // Dönüş noktası: asistan çalışıyorsa farm merkezi, değilse gezinin başladığı yer
    m_trip.returnTo = m_assistant.Running() ? m_assistant.Center() : m_world.pos;
    m_trip.status = reason;
    if (m_motion.owner == "assistant" || m_motion.owner == "loot")
        StopMoving(true, "hizmet gezisi");
    if (m_services.townBefore && !m_world.dead)
    {
        if (IsMoving())
            StopMoving(true, "kasabaya dönüş");
        SendGame(MakeTownPacket());
        m_trip.step = Trip::Step::Town;
        m_trip.townFrom = m_world.pos;
        m_trip.townDeadline = SteadyMs() + 12000;
    }
    m_lootRun.bundle = 0;
    std::string list;
    for (const auto& l : m_trip.legs)
        list += (list.empty() ? "" : ", ") + l;
    LOG_INFO("[{}] Hizmet gezisi başladı ({}): {}", GetName(), reason, list);
    ++m_world.revision;
    return true;
}

void PlayerCharacter::FinishTrip(const std::string& status, bool attention)
{
    if (!m_trip.active)
        return;
    if (m_motion.owner == "services")
        StopMoving(true, "hizmet gezisi bitti");
    m_trip.active = false;
    m_publicTripActive.store(false);
    m_trip.status = status;
    m_trip.attention = attention;
    (attention ? LOG_WARN("[{}] Hizmet gezisi durdu: {}", GetName(), status) : LOG_INFO("[{}] Hizmet gezisi: {}", GetName(), status));
    ++m_world.revision;
}

void PlayerCharacter::TripOpFailed(const std::string& error)
{
    m_trip.waiting = false;
    if (!m_trip.ops.empty())
        m_trip.ops.pop_front(); // bu işlem atlanır
    if (++m_trip.failures >= kMaxTripFailures)
        FinishTrip("dikkat gerekiyor: " + error, true);
    else
        LOG_WARN("[{}] Hizmet işlemi başarısız: {}", GetName(), error);
}

bool PlayerCharacter::SellCandidate(const ItemSlot& item) const
{
    if (!Movable(item) || m_unsellableItems.contains(item.id))
        return false;
    // Görev / takas-satış dışı bant (900000000+) ve satılamaz (saleType == 2, needRace kısıtlaması) eşyalar asla satılmaz
    if ((item.id % 1000000000u) >= 900000000u)
        return false;
    const auto& gdCheck = GameData::Get(m_world.isKo1298);
    if (const auto* bCheck = gdCheck.FindItemBasic(item.id))
    {
        if (bCheck->saleType == 2)
            return false;
        const int nr = bCheck->needRace;
        if (nr == 20 || nr == 50 || nr == 70 || nr == 71 || nr == 73 || nr == 74 || nr == 76 || nr == 77)
            return false;
    }
    const std::string disposition = m_lootSettings.Disposition(item.id, m_world.isKo1298);
    if (disposition == "sell")
        return true;
    if (!m_services.sell.allExceptProtected || disposition == "protect" || (disposition == "warehouse" && m_services.bank.enabled))
        return false;
    if (std::any_of(m_services.supply.items.begin(), m_services.supply.items.end(), [&](const SupplyItem& s) { return s.itemId == item.id; }))
        return false;
    // Asistanda seçili HP/MP iksirleri her zaman korunur
    const auto& ap = m_assistant.Profile();
    if ((ap.hp.itemId && ap.hp.itemId == item.id) || (ap.mp.itemId && ap.mp.itemId == item.id))
        return false;
    const ItemMeta meta = LookupItem(item.id, m_world.isKo1298);
    if (!meta.known || meta.sellPrice <= 0)
        return false;
    // Sarf malzemeleri (HP/MP potları, ok, kurt) ve 1298 pot/scroll grupları "korunanlar dışında sat" ile asla satılmaz
    if (meta.consumable != ConsumableKind::None)
        return false;
    const auto& gd = GameData::Get(m_world.isKo1298);
    if (gd.itemSkills.contains(item.id))
        return false; // Skill/buff tükettiği eşya (pot, ts, prayer, vb.)
    if (const auto* basic = gd.FindItemBasic(item.id))
    {
        if (basic->sellGroup == 253 || basic->sellGroup == 254)
            return false; // 1298 potçu (253) ve upgrade/enchant scroll (254)
    }
    return true;
}

void PlayerCharacter::BuildTripOps()
{
    using Kind = TripOp::Kind;
    m_trip.ops.clear();
    const std::string& leg = m_trip.legs[m_trip.leg];
    const bool sellHere = leg == "sell" || (leg == "repair" && m_services.sell.enabled && m_services.sell.npc.SameAs(m_services.repair.npc));
    if (sellHere)
        for (size_t slot = 0; slot < m_state.inventory.size(); ++slot)
        {
            const auto& item = m_state.inventory[slot];
            if (SellCandidate(item))
                m_trip.ops.push_back({Kind::Sell, item.id, uint8(slot), 2, uint16(std::max<int>(1, item.count))});
        }
    if (leg == "repair")
        for (size_t slot = 0; slot < m_state.equipment.size(); ++slot)
        {
            const auto& item = m_state.equipment[slot];
            const ItemMeta meta = item.id ? LookupItem(item.id, m_world.isKo1298) : ItemMeta{};
            if (meta.known && meta.maxDurability > 1 && !meta.stackable && item.durability < meta.maxDurability)
                m_trip.ops.push_back({Kind::Repair, item.id, uint8(slot), 1, 1});
        }
    if (leg == "repair" && m_services.repair.includeInventory)
        for (size_t slot = 0; slot < m_state.inventory.size(); ++slot)
        {
            const auto& item = m_state.inventory[slot];
            const ItemMeta meta = item.id ? LookupItem(item.id, m_world.isKo1298) : ItemMeta{};
            // Satılacak eşya tamir edilmez
            if (meta.known && meta.maxDurability > 1 && !meta.stackable && item.durability < meta.maxDurability && !SellCandidate(item))
                m_trip.ops.push_back({Kind::Repair, item.id, uint8(slot), 2, 1});
        }
    if (leg == "supply")
        for (const auto& want : m_services.supply.items)
        {
            const int have = ItemCount(m_state, want.itemId);
            if (have >= want.minCount)
                continue;
            int dest = -1;
            for (size_t slot = 0; slot < m_state.inventory.size() && dest < 0; ++slot)
                if (m_state.inventory[slot].id == want.itemId && LookupItem(want.itemId, m_world.isKo1298).stackable)
                    dest = int(slot);
            for (size_t slot = 0; slot < m_state.inventory.size() && dest < 0; ++slot)
                if (!m_state.inventory[slot].id)
                    dest = int(slot);
            if (dest < 0)
                continue;
            const uint16 count = uint16(LookupItem(want.itemId, m_world.isKo1298).stackable ? want.targetCount - have : 1);
            TripOp op{Kind::Buy, want.itemId, uint8(dest), 2, count};
            op.page = want.page;
            op.shopSlot = want.shopSlot;
            // Sayfa/yuva verilmediyse dükkan listesinden (1298: sell_group, USKO: itemsell_table) bulunur
            if (!want.page && !want.shopSlot)
            {
                const auto found = GameData::Get(m_world.isKo1298).FindShopSlot(m_trip.groupId, want.itemId);
                if (!found)
                {
                    LOG_WARN("[{}] İkmal ürünü bu dükkanda yok: {} (grup={})", GetName(), want.itemId, m_trip.groupId);
                    continue;
                }
                op.page = found->page;
                op.shopSlot = found->slot;
            }
            m_trip.ops.push_back(op);
        }
    if (leg == "bank" && m_state.bankKnown)
    {
        auto bank = m_state.bank; // yerleşim planı için kopya
        for (size_t slot = 0; slot < m_state.inventory.size(); ++slot)
        {
            const auto& item = m_state.inventory[slot];
            if (!Movable(item) || m_lootSettings.Disposition(item.id, m_world.isKo1298) != "warehouse")
                continue;
            const uint16 count = uint16(std::max<int>(1, item.count));
            const bool stackable = LookupItem(item.id, m_world.isKo1298).stackable;
            int target = -1;
            for (size_t b = 0; b < bank.size() && target < 0; ++b)
                if (stackable && bank[b].id == item.id && bank[b].count + count <= kBankStack)
                    target = int(b);
            for (size_t b = 0; b < bank.size() && target < 0; ++b)
                if (!bank[b].id)
                    target = int(b);
            if (target < 0)
                break; // banka dolu
            bank[target].id = item.id;
            bank[target].count = int16(bank[target].count + count);
            TripOp op{Kind::Deposit, item.id, uint8(slot), 2, count};
            op.page = uint8(target / kBankPageSlots);
            op.bankSlot = uint8(target % kBankPageSlots);
            m_trip.ops.push_back(op);
        }
    }
}

void PlayerCharacter::TickServices(int64_t now)
{
    // 1298/1299: çevredeki Sundries / Potçu / Inn Hostess NPC konumlarını otomatik öğren ve data_1298/npc_positions.json'a kaydet
    if (m_world.isKo1298 && m_world.zone > 0 && now >= m_npcLearnNextAt)
    {
        m_npcLearnNextAt = now + 3000;
        for (const auto& [id, actor] : m_world.npcs)
        {
            const int type = ClassifyServiceNpcType(actor);
            if (type == 0)
                continue;
            NpcPositionRow row;
            row.name = actor.name;
            row.zone = int(m_world.zone);
            row.x = actor.pos.x;
            row.y = actor.pos.y;
            row.z = actor.pos.z;
            row.ssid = actor.ssid;
            row.type = type;
            row.tag = "ko_1298";
            row.nation = actor.nation;
            if (GameData::RecordNpcPosition1298(row))
                LOG_INFO("[{}] 1298 hizmet NPC'si öğrenildi: {} (bölge {}, tür {}, {:.1f}, {:.1f})",
                    GetName(), row.name, row.zone, row.type, row.x, row.z);
        }
    }
    if (m_world.dead)
    {
        if (m_trip.active)
            FinishTrip("öldü", true);
        return;
    }
    if (!m_trip.active)
    {
        if (!m_services.enabled || now < m_trip.nextAt || m_combat.castingSkill)
            return;
        m_trip.nextAt = now + 2000; // eşikler 2 sn'de bir denetlenir
        const int free = FreeSlots(m_state);
        const auto has = [&](const char* disposition) {
            return std::any_of(m_state.inventory.begin(), m_state.inventory.end(),
                [&](const ItemSlot& i) { return Movable(i) && m_lootSettings.Disposition(i.id, m_world.isKo1298) == disposition; });
        };
        const bool sellable = std::any_of(m_state.inventory.begin(), m_state.inventory.end(), [&](const ItemSlot& i) { return SellCandidate(i); });
        const bool full = free < m_services.freeSlotsBelow;
        const bool needRepair = m_services.repair.enabled && MinDurabilityPercent(m_state) <= m_services.repair.thresholdPercent;
        const bool needSell = m_services.sell.enabled && full && sellable;
        bool needSupply = m_services.supply.enabled
            && std::any_of(m_services.supply.items.begin(), m_services.supply.items.end(),
                [&](const SupplyItem& i) { return ItemCount(m_state, i.itemId) < i.minCount; });
        const bool needRepairOnly = needRepair;
        // Birlikte ziyaret: RPR'ye gidince pot al / pot almaya gidince RPR yap
        const bool supplyVisit = needSupply && m_services.supply.repairOnVisit && m_services.repair.enabled;
        const bool repairVisit = needRepair && m_services.repair.supplyOnVisit && m_services.supply.enabled && !m_services.supply.items.empty();
        needSupply = needSupply || repairVisit;
        const bool needBank = m_services.bank.enabled && full && has("warehouse") && m_state.bankKnown;
        std::vector<std::string> legs;
        const bool sellAtRepair = m_services.sell.enabled && m_services.repair.enabled && m_services.sell.npc.SameAs(m_services.repair.npc);
        if (needRepair || supplyVisit || (needSell && sellAtRepair))
            legs.push_back("repair");
        if (needSell && !sellAtRepair)
            legs.push_back("sell");
        if (needSupply)
            legs.push_back("supply");
        if (needBank)
            legs.push_back("bank");
        if (!legs.empty())
            StartTrip(std::move(legs), needRepairOnly ? "tamir" : full ? "envanter dolu" : "ikmal");
        return;
    }

    if (m_trip.waiting)
    {
        // Banka adımı: Inn menüsü gelmedi -> depo doğrudan istenir
        if (m_trip.bankDirectAt && now >= m_trip.bankDirectAt && m_trip.step == Trip::Step::Opening)
        {
            m_trip.bankDirectAt = 0;
            m_trip.waitUntil = now + kRequestTimeoutMs;
            SendGame(MakeWarehouseOpenPacket(m_trip.npcId, m_world.isKo1298));
        }
        if (now > m_trip.waitUntil)
            TripOpFailed("sunucu yanıt vermedi");
        return;
    }

    using Step = Trip::Step;
    if (m_trip.step == Step::Returning)
        return; // dönüş yürüyüşünün sonucu bekleniyor

    // Gitmeden önce Town: konum değişince (ışınlandı) 2 sn beklenir; 12 sn'de gelmezse yürüyüşle devam
    if (m_trip.step == Step::Town)
    {
        if (!m_trip.settledAt && Flat(m_world.pos, m_trip.townFrom) > 15)
            m_trip.settledAt = now;
        if ((m_trip.settledAt && now - m_trip.settledAt >= 2000) || now > m_trip.townDeadline)
        {
            m_trip.step = Step::Approach;
            m_trip.settledAt = 0;
        }
        return;
    }

    if (m_trip.leg >= m_trip.legs.size() && m_trip.step != Step::Chat && m_services.chatBeforeReturn && !m_social.Party().empty())
    {
        // Farma dönmeden önce partiye yaz, 2 sn sonra dön
        SendGame(MakeChatPacket(3, m_services.chatText));
        m_trip.step = Step::Chat;
        m_trip.settledAt = now;
        return;
    }
    if (m_trip.step == Step::Chat && now - m_trip.settledAt < 2000)
        return;

    if (m_trip.leg >= m_trip.legs.size())
    {
        m_trip.step = Step::Returning;
        m_trip.status = "farm noktasına dönüyor";
        MoveTo(m_trip.returnTo, "services", [this](bool arrived, const std::string& reason) {
            FinishTrip(arrived ? "tamamlandı" : "dönüş yarıda kaldı: " + reason, !arrived);
        });
        ++m_world.revision;
        return;
    }

    const std::string& leg = m_trip.legs[m_trip.leg];
    const ServiceNpc& cfg = leg == "repair" ? m_services.repair.npc : leg == "sell" ? m_services.sell.npc
        : leg == "supply" ? m_services.supply.npc : m_services.bank.npc;

    if (m_trip.step == Step::Approach)
    {
        std::string error;
        const auto target = ResolveServiceNpc(cfg, m_world.zone, m_world.pos, m_world.isKo1298, m_world.npcs, error);
        if (!target)
        {
            FinishTrip(std::format("{}: {}", leg, error), true);
            return;
        }
        if (target->zone != m_world.zone)
        {
            FinishTrip(std::format("{} NPC'si başka bölgede ({})", leg, target->zone), true);
            return;
        }
        const NpcActor* npc = MatchServiceNpc(m_world.npcs, *target);
        const Position goal = npc ? npc->pos : target->pos;
        const float distance = Flat(goal, m_world.pos);
        if (!npc || distance > kNpcRange)
        {
            if (!IsMoving() || m_motion.owner != "services")
            {
                if (!npc && distance < 5)
                {
                    TripOpFailed(std::format("{} NPC'si görünmüyor", leg));
                    if (m_trip.active)
                        ++m_trip.leg;
                    return;
                }
                m_trip.status = std::format("{} NPC'sine gidiyor", leg);
                MoveTo(npc ? Short(m_world.pos, goal, kNpcApproach) : goal, "services", [this](bool arrived, const std::string& reason) {
                    if (!arrived && reason.rfind("NAV_", 0) == 0)
                        FinishTrip("NPC'ye rota bulunamadı (" + reason + ")", true);
                });
                ++m_world.revision;
            }
            return;
        }
        if (IsMoving())
        {
            StopMoving(true, "NPC");
            return;
        }
        m_trip.npcId = npc->id;
        m_trip.step = Step::Opening;
        m_trip.status = std::format("{} NPC'si açılıyor", leg);
        // Banka da istemci gibi NPC olayıyla açılır: Inn menüsü (WIZ_WAREHOUSE 16) gelince depo istenir;
        // menü gelmezse bankDirectAt'te depo doğrudan istenir
        if (m_world.isKo1298)
            SendGame(MakeTargetSelectPacket(int32(npc->id), true, true));
        SendGame(MakeNpcOpenPacket(npc->id, m_world.isKo1298));
        m_trip.bankDirectAt = leg == "bank" ? now + kBankDirectMs : 0;
        m_trip.waiting = true;
        m_trip.waitUntil = now + kRequestTimeoutMs;
        ++m_world.revision;
        return;
    }

    if (m_trip.step == Step::Working)
    {
        if (m_trip.ops.empty())
        {
            ++m_trip.leg;
            m_trip.step = Step::Approach;
            m_trip.npcId = 0;
            ++m_world.revision;
            return;
        }
        const TripOp& op = m_trip.ops.front();
        using Kind = TripOp::Kind;
        switch (op.kind)
        {
        case Kind::Sell:
            m_trip.status = "satıyor";
            if (m_world.isKo1298 && m_trip.npcId && m_world.target.id != int32(m_trip.npcId))
                SendGame(MakeTargetSelectPacket(int32(m_trip.npcId), true, true));
            SendGame(MakeShopSellPacket(m_trip.groupId, m_trip.npcId, op.itemId, op.slot, op.count, m_world.isKo1298));
            break;
        case Kind::Repair:
            m_trip.status = "tamir ediyor";
            if (m_world.isKo1298 && m_trip.npcId && m_world.target.id != int32(m_trip.npcId))
                SendGame(MakeTargetSelectPacket(int32(m_trip.npcId), true, true));
            SendGame(MakeRepairPacket(op.storage, op.slot, m_trip.npcId, op.itemId, m_world.isKo1298));
            break;
        case Kind::Buy:
            m_trip.status = "satın alıyor";
            if (m_world.isKo1298 && m_trip.npcId && m_world.target.id != int32(m_trip.npcId))
                SendGame(MakeTargetSelectPacket(int32(m_trip.npcId), true, true));
            SendGame(MakeShopBuyPacket(m_trip.groupId, m_trip.npcId, op.itemId, op.slot, op.count, op.page, op.shopSlot, m_world.isKo1298));
            break;
        case Kind::Deposit:
            m_trip.status = "bankaya koyuyor";
            SendGame(MakeWarehouseDepositPacket(m_trip.npcId, op.itemId, op.page, op.slot, op.bankSlot, op.count, m_world.isKo1298));
            break;
        }
        m_trip.waiting = true;
        m_trip.waitUntil = now + kRequestTimeoutMs;
    }
}

void PlayerCharacter::RecvServicePacket(Packet& packet)
{
    if (!m_trip.active)
    {
        RecvManualService(packet); // el ile dükkan / banka işlemleri
        return;
    }
    if (!m_trip.waiting || packet.size() == 0)
        return;
    PacketReader r(packet);
    using Step = Trip::Step;
    using Kind = TripOp::Kind;
    try
    {
        const uint8 op = packet.GetOpcode();
        if (m_trip.step == Step::Opening)
        {
            const bool bankLeg = m_trip.legs[m_trip.leg] == "bank";
            if (!bankLeg && (op == WIZ_TRADE_NPC || op == WIZ_REPAIR_NPC))
                m_trip.groupId = r.get<uint32>();
            else if (bankLeg && op == WIZ_WAREHOUSE)
            {
                const uint8 sub = r.get<uint8>();
                if (sub == 16)
                {
                    // Inn menüsü: depo açma isteği (istemcinin Depo düğmesi)
                    m_trip.bankDirectAt = 0;
                    m_trip.waitUntil = SteadyMs() + kRequestTimeoutMs;
                    m_trip.status = "banka açılıyor";
                    SendGame(MakeWarehouseOpenPacket(m_trip.npcId, m_world.isKo1298));
                    ++m_world.revision;
                    return;
                }
                if (sub != 1)
                    return;
                m_trip.bankDirectAt = 0;
                const uint8 status = r.get<uint8>();
                const bool opened = m_world.isKo1298 ? (r.remaining() >= 4 + CharacterState::BankSlots * 8) : (status == 1);
                if (!opened)
                {
                    TripOpFailed("banka açılamadı");
                    if (m_trip.active)
                        ++m_trip.leg, m_trip.step = Step::Approach;
                    return;
                }
            }
            else
                return;
            m_trip.waiting = false;
            m_trip.step = Step::Working;
            BuildTripOps();
            ++m_world.revision;
            return;
        }
        if (m_trip.step != Step::Working || m_trip.ops.empty())
            return;
        const TripOp current = m_trip.ops.front();
        if (op == WIZ_ITEM_TRADE && (current.kind == Kind::Sell || current.kind == Kind::Buy))
        {
            const uint8 status = r.get<uint8>();
            if (status != 1)
            {
                const uint8 code = status == 0 && !r.empty() ? r.get<uint8>() : status;
                if (current.kind == Kind::Sell && current.itemId)
                {
                    m_unsellableItems.insert(current.itemId);
                    LOG_WARN("[{}] Satılamayan eşya atlandı (item={}, yuva={}, kod={})", GetName(), current.itemId, current.slot, code);
                    m_trip.waiting = false;
                    m_trip.ops.pop_front();
                    return;
                }
                TripOpFailed(std::format("dükkan reddetti ({})", code));
                return;
            }
            m_state.coins = r.get<uint32>();
            auto& slot = m_state.inventory[current.slot];
            if (current.kind == Kind::Sell)
                slot = {};
            else
            {
                if (slot.id != current.itemId)
                    slot = ItemSlot{current.itemId, int16(LookupItem(current.itemId, m_world.isKo1298).maxDurability), 0};
                slot.count = int16(slot.count + current.count);
            }
        }
        else if (op == WIZ_ITEM_REPAIR && current.kind == Kind::Repair)
        {
            if (r.get<uint8>() != 1)
            {
                LOG_WARN("[{}] Hizmet tamiri reddedildi: npc={}, hedef={}, depo={}, yuva={}, item={}, noah={}, ham={}",
                    GetName(), m_trip.npcId, m_world.target.id, current.storage, current.slot, current.itemId,
                    m_state.coins, packet.ToHex());
                // Tamir reddedildi (Noah yetmedi vb.): kalan tamirler atlanır, gezi sürer
                std::erase_if(m_trip.ops, [](const TripOp& o) { return o.kind == Kind::Repair; });
                m_trip.waiting = false;
                return;
            }
            m_state.coins = r.get<uint32>();
            auto& item = current.storage == 1 ? m_state.equipment[current.slot] : m_state.inventory[current.slot];
            item.durability = int16(LookupItem(item.id, m_world.isKo1298).maxDurability);
        }
        else if (op == WIZ_WAREHOUSE && current.kind == Kind::Deposit)
        {
            if (r.get<uint8>() != 2)
                return;
            if (r.get<uint8>() != 1)
            {
                TripOpFailed("banka yatırmayı reddetti");
                return;
            }
            const size_t index = size_t(current.page) * kBankPageSlots + current.bankSlot;
            auto& stored = m_state.bank[index];
            const ItemSlot moved = m_state.inventory[current.slot];
            if (stored.id != moved.id)
                stored = moved, stored.count = 0;
            stored.count = int16(stored.count + current.count);
            m_state.inventory[current.slot] = {};
        }
        else
            return;
        m_trip.ops.pop_front();
        m_trip.waiting = false;
        m_trip.failures = 0;
        RefreshInfo();
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] 0x{:02X} hizmet paketi okunamadı: {} ({})", GetName(), packet.GetOpcode(), ex.what(), packet.ToHex());
    }
}

nlohmann::json PlayerCharacter::ServicesJson() const
{
    nlohmann::json trip = {{"active", m_trip.active}, {"status", m_trip.status}, {"attention", m_trip.attention}};
    if (m_trip.active)
    {
        trip["legs"] = m_trip.legs;
        trip["leg"] = m_trip.leg;
        trip["pending"] = m_trip.ops.size();
    }
    return {{"services", std::move(trip)},
        {"loot", {{"enabled", m_lootSettings.enabled}, {"status", m_lootRun.status}, {"bundles", m_loot.Bundles().size()},
                     {"rules", m_lootSettings.rules.size()}}}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionLootConfigure(const nlohmann::json& args)
{
    // Kurallar Web'in eşya kurallarından gelir; seçenekler verilmezse önceki seçenekler korunur
    auto options = args.value("options", nlohmann::json());
    if (!options.is_object())
        options = m_lootSettings.options;
    m_lootSettings = LootSettings::FromJson(args.value("rules", nlohmann::json::array()), options);
    ++m_world.revision;
    return {{"enabled", m_lootSettings.enabled}, {"rules", m_lootSettings.rules.size()}};
}

nlohmann::json PlayerCharacter::ActionServicesConfigure(const nlohmann::json& args)
{
    m_services = ServiceSettings::FromJson(args.value("settings", nlohmann::json::object()));
    if (!m_services.enabled && m_trip.active)
        FinishTrip("hizmetler kapatıldı", false);
    ++m_world.revision;
    return {{"enabled", m_services.enabled}};
}

nlohmann::json PlayerCharacter::ActionServicesRun(const nlohmann::json& args)
{
    // Tek hizmet el ile: repair | sell | supply | bank
    const std::string service = args.value("service", std::string());
    if (service != "repair" && service != "sell" && service != "supply" && service != "bank")
        throw std::runtime_error("service repair, sell, supply veya bank olmalı");
    const ServiceNpc& npc = service == "repair" ? m_services.repair.npc : service == "sell" ? m_services.sell.npc
        : service == "supply" ? m_services.supply.npc : m_services.bank.npc;
    if (!npc.Valid())
        throw std::runtime_error("Bu hizmetin NPC'si ayarlanmamış");
    if (m_trip.active)
        throw std::runtime_error("Hizmet gezisi zaten sürüyor");
    if (!StartTrip({service}, "el ile"))
        throw std::runtime_error("Gezi başlatılamadı");
    return ServicesJson();
}

nlohmann::json PlayerCharacter::ActionServicesStop(const nlohmann::json&)
{
    FinishTrip("durduruldu", false);
    return ServicesJson();
}
