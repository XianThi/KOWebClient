// ============================================================================
//  Savaş: hedef seçimi, skill kullanımı (büyü süresi, mermi, bekleme), iksir, normal vuruş ve savaş asistanı.
//  Asistan karar verir (Assistant::Decide), karakter kararı el ile kullanılan eylemlerle aynı yoldan uygular.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include <algorithm>
#include "Core/Logger.h"

#include <climits>
#include <cmath>
#include <format>

namespace
{
constexpr size_t kRightHand = 6;     // MYINFO ekipman sırası (EquipmentSlot): 6 sağ el, 8 sol el
constexpr size_t kLeftHand = 8;
constexpr float kSelfSize = 1.f;     // oyuncu gövde boyu (yakın dövüş menzili hesabı)
constexpr float kProjectileSpeed = 25.f; // mermi uçuş hızı tahmini (m/sn); çarpma paketi bu gecikmeyle gönderilir
constexpr int64_t kMinReuseMs = 300;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

struct Weapon
{
    bool armed = false;
    float interval = 1.f; // sn
    int range = 0;        // onda bir metre
    int rightKind = 0, leftKind = 0;
};

Weapon ReadWeapon(const CharacterState& state)
{
    Weapon w;
    const auto& data = GameData::Get(state.isKo1298);
    const ItemBasicRow* right = state.equipment[kRightHand].id ? data.FindItemBasic(state.equipment[kRightHand].id) : nullptr;
    const ItemBasicRow* left = state.equipment[kLeftHand].id ? data.FindItemBasic(state.equipment[kLeftHand].id) : nullptr;
    w.rightKind = right ? right->kind : 0;
    w.leftKind = left ? left->kind : 0;
    const ItemBasicRow* main = right && right->attackInterval > 0 ? right : left && left->attackInterval > 0 ? left : nullptr;
    if (main)
    {
        w.armed = true;
        w.interval = std::clamp(main->attackInterval / 100.f, 0.2f, 10.f);
        w.range = main->attackRange;
    }
    return w;
}
} // namespace

// ------------------------------------------------------------------------------------------------
// Temel işlemler (strand üzerinde)
// ------------------------------------------------------------------------------------------------

std::string PlayerCharacter::SelectTarget(int32 targetId)
{
    if (targetId <= 0)
    {
        m_world.target = {};
        ++m_world.revision;
        return {};
    }
    if (!m_world.npcs.contains(uint32(targetId)) && !m_world.users.contains(uint32(targetId)))
        return std::format("Hedef çevrede değil: {}", targetId);
    if (m_world.dead)
        return "Karakter ölü";
    if (auto npc = m_world.npcs.find(uint32(targetId)); npc != m_world.npcs.end() && npc->second.dead)
        return "Hedef ölü";
    if (m_world.target.id == targetId)
        return {};
    m_world.target = {};
    m_world.target.id = targetId;
    ++m_world.revision;
    SendGame(MakeTargetSelectPacket(targetId, true, m_world.isKo1298));
    m_gameClock.lastTargetPoll = SteadyMs();
    return {};
}

bool PlayerCharacter::SkillReady(uint32 skillId, int64_t now) const
{
    const SkillRow* skill = GameData::Get(m_world.isKo1298).FindSkill(skillId);
    if (!skill)
        return false;
    if (auto it = m_combat.readyAt.find(skillId); it != m_combat.readyAt.end() && it->second > now)
        return false;
    return SkillBlocker(m_state, *skill).empty() && (skill->exhaustHp <= 0 || m_state.hp > skill->exhaustHp);
}

float PlayerCharacter::AttackRange(const NpcActor* target) const
{
    const Weapon weapon = ReadWeapon(m_state);
    return BasicAttackRange(m_world.zone, weapon.range, kSelfSize, target ? target->size : 1.f, target ? target->ssid : 0, !weapon.armed);
}

std::string PlayerCharacter::CastSkill(uint32 skillId, int32 targetId, const Position* aim)
{
    const SkillRow* skill = GameData::Get(m_world.isKo1298).FindSkill(skillId);
    if (!skill)
        return std::format("Bilinmeyen skill: {}", skillId);
    if (m_world.dead)
        return "Karakter ölü";
    const int64_t now = SteadyMs();
    if (m_combat.castingSkill)
        return "Başka bir büyü sürüyor";
    if (!SkillReady(skillId, now))
    {
        if (m_state.mp < skill->exhaustMp)
            return std::format("MP yetersiz ({} / {})", m_state.mp, skill->exhaustMp);
        if (const std::string blocker = SkillBlocker(m_state, *skill); !blocker.empty())
            return "Skill kullanılamaz: " + blocker;
        return "Skill bekleme süresinde";
    }

    const int32 self = int32(m_world.selfId);
    Position point = m_world.pos;
    int32 target = targetId;
    const NpcActor* npc = targetId > 0 && m_world.npcs.contains(uint32(targetId)) ? &m_world.npcs.at(uint32(targetId)) : nullptr;
    const UserActor* user = targetId > 0 && m_world.users.contains(uint32(targetId)) ? &m_world.users.at(uint32(targetId)) : nullptr;
    switch (ClassifySkillTarget(skill->target))
    {
    case SkillTargetRule::Self:
        target = self;
        break;
    case SkillTargetRule::Friendly:
    case SkillTargetRule::Party:
        if (target <= 0 || target == self)
            target = self;
        else if (!user && !(ClassifySkillTarget(skill->target) == SkillTargetRule::Party
                     && std::any_of(m_social.Party().begin(), m_social.Party().end(), [&](const PartyMember& m) { return int32(m.id) == target; })))
            return "Dost bir oyuncu seçilmeli";
        break;
    case SkillTargetRule::Hostile:
        if (!npc && !user)
            return "Çevrede bir düşman hedef seçilmeli";
        if (user && user->nation == m_state.nation)
            return "Hedef dost";
        if (npc && !npc->IsMonster())
            return "Hedef saldırılabilir değil";
        break;
    case SkillTargetRule::AnyActor:
        if (!npc && !user)
            return "Çevrede bir hedef seçilmeli";
        break;
    case SkillTargetRule::SelfArea:
        target = -1;
        break;
    case SkillTargetRule::GroundArea:
        target = -1;
        if (aim)
            point = *aim;
        else if (npc)
            point = npc->pos;
        else if (user)
            point = user->pos;
        else
            return "Yer hedefi gerekli";
        break;
    default:
        return "Bu skill'in hedef türü desteklenmiyor";
    }
    if (target > 0 && target != self && (npc || user))
    {
        const Position& at = npc ? npc->pos : user->pos;
        point = at;
        const float range = skill->validDistance > 0 ? skill->validDistance + (npc ? npc->size : 1.f) : AttackRange(npc);
        if (Flat(at, m_world.pos) > range + 0.5f)
            return std::format("Hedef menzil dışında ({:.1f} m)", Flat(at, m_world.pos));
    }
    // Büyü süreli ve mermili skill'ler yürürken atılamaz (istemci durur)
    if (IsMoving() && (skill->castTime > 0 || skill->flyingFx))
        StopMoving(true, "skill");

    const int32 token = skill->flyingFx ? (m_combat.projectileToken = (m_combat.projectileToken % 29900) + 1) : 0;
    SkillCast cast;
    try
    {
        cast = BuildSkillCast(*skill, self, target, point, token, m_world.isKo1298);
    }
    catch (const std::exception& ex)
    {
        return ex.what();
    }
    if (skill->flyingFx && cast.arrowCount > 1)
        m_combat.projectileToken = ((token + cast.arrowCount - 1) % 29900) + 1;
    for (const auto& packet : cast.immediate)
        SendGame(packet);
    m_combat.readyAt[skillId] = now + std::max<int64_t>(kMinReuseMs, int64_t(cast.reuseSeconds * 1000));
    if (cast.completion)
    {
        m_combat.castingSkill = skillId;
        m_combat.castEndsAt = now + int64_t(cast.castSeconds * 1000);
        m_combat.completion = std::move(cast.completion);
    }
    if (!cast.impacts.empty())
    {
        const float distance = target > 0 && target != self ? Flat(point, m_world.pos) : 0.f;
        const int64_t flight = m_world.isKo1298
            ? std::clamp<int64_t>(int64_t(distance * 18.f), 40, 350)
            : std::clamp<int64_t>(int64_t(distance / kProjectileSpeed * 1000), 100, 1500);
        const int64_t impactAt = now + int64_t(cast.castSeconds * 1000) + flight;
        for (auto& pkt : cast.impacts)
            m_combat.delayed.push_back({impactAt, std::move(pkt)});
    }
    LOG_DEBUG("[{}] Skill {} ({}) -> {}", GetName(), skill->name, skillId, target);
    ++m_world.revision;
    return {};
}

std::string PlayerCharacter::UseItem(uint32 itemId)
{
    if (m_world.dead)
        return "Karakter ölü";
    const auto& inventory = m_state.inventory;
    const bool owned = std::any_of(inventory.begin(), inventory.end(), [&](const ItemSlot& s) { return s.id == itemId && s.count > 0; });
    if (!owned)
        return std::format("Envanterde yok: {}", itemId);
    const SkillRow* skill = GameData::Get(m_world.isKo1298).ItemSkill(itemId);
    if (!skill)
        return "Bu eşya kullanılamıyor";
    const int64_t now = SteadyMs();
    if (auto it = m_combat.readyAt.find(skill->id); it != m_combat.readyAt.end() && it->second > now)
        return "Eşya bekleme süresinde";
    // Gecikmeli iyileştirme iksirleri (kendine, 3. tür, büyü süreli): aşama 1 yok, süre sonunda aşama 3; başka işi engellemez
    const bool delayed = skill->castTime > 0 && skill->target == 1 && skill->primaryType == 3 && skill->secondaryType == 0
        && skill->flyingFx == 0 && skill->startDamage > 0;
    if (!delayed)
        return CastSkill(skill->id, int32(m_world.selfId));
    const int32 self = int32(m_world.selfId);
    m_combat.delayed.push_back({now + skill->castTime * 100, MakeMagicPacket(3, skill->id, self, self, {}, 0, m_world.isKo1298)});
    m_combat.readyAt[skill->id] = now + std::max<int64_t>(kMinReuseMs, skill->castTime * 100 + skill->recastTime * 100);
    LOG_DEBUG("[{}] Eşya kullanıldı: {} ({})", GetName(), itemId, skill->name);
    return {};
}

std::string PlayerCharacter::BasicAttack(uint32 targetId)
{
    if (m_world.dead)
        return "Karakter ölü";
    auto it = m_world.npcs.find(targetId);
    if (it == m_world.npcs.end() || !it->second.IsMonster())
        return "Çevrede saldırılabilir bir hedef seçilmeli";
    if (m_combat.castingSkill)
        return "Büyü sürüyor";
    const int64_t now = SteadyMs();
    if (now < m_combat.nextBasicAt)
        return "Vuruş bekleme süresinde";
    const Weapon weapon = ReadWeapon(m_state);
    // Okçu: yayla normal vuruş Archery skill'idir
    if (const uint32 archery = ArcherySkill(m_state.classId, m_world.zone, weapon.rightKind, weapon.leftKind))
    {
        auto error = CastSkill(archery, int32(targetId));
        if (error.empty())
            m_combat.nextBasicAt = now + int64_t(weapon.interval * 1000);
        return error;
    }
    const NpcActor& npc = it->second;
    const float distance = Flat(npc.pos, m_world.pos);
    if (distance > AttackRange(&npc) + 0.2f)
        return std::format("Hedef menzil dışında ({:.1f} m)", distance);
    if (IsMoving())
        StopMoving(true, "vuruş");
    try
    {
        SendGame(MakeBasicAttackPacket(targetId, weapon.interval, distance, kSelfSize, npc.size, npc.ssid, m_world.isKo1298));
    }
    catch (const std::exception& ex)
    {
        return ex.what();
    }
    m_combat.nextBasicAt = now + int64_t(weapon.interval * 1000);
    return {};
}

// ------------------------------------------------------------------------------------------------
// Tick ve olaylar
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::TickCombat(int64_t now)
{
    if (m_combat.castingSkill && now >= m_combat.castEndsAt)
    {
        if (m_combat.completion && !m_world.dead)
            SendGame(*m_combat.completion);
        m_combat.completion.reset();
        m_combat.castingSkill = 0;
        ++m_world.revision;
    }
    if (!m_combat.delayed.empty())
    {
        for (auto& d : m_combat.delayed)
            if (d.at <= now && !m_world.dead)
                SendGame(d.packet);
        std::erase_if(m_combat.delayed, [&](const CombatState::Delayed& d) { return d.at <= now; });
    }
}

void PlayerCharacter::OnCombatEvents(const WorldReply& reply)
{
    const int64_t now = SteadyMs();
    // KS koruması: başka bir oyuncunun yaratığa vuruşu / skill etkisi kaydedilir; ölen yaratığın kaydı silinir
    auto claim = [&](uint32 attacker, int32 target) {
        if (target < 0 || attacker == m_world.selfId || !m_world.users.contains(attacker) || !m_world.npcs.contains(uint32(target)))
            return;
        m_claims[uint32(target)] = {attacker, now};
    };
    if (reply.attack)
    {
        if (reply.attack->result == 2)
            m_claims.erase(reply.attack->target);
        else if (reply.attack->result == 1)
            claim(reply.attack->attacker, int32(reply.attack->target));
    }
    if (reply.magic)
        m_assistant.OnMagicEvent(*reply.magic, m_world.selfId, m_world.isKo1298, now);
    if (reply.magic && reply.magic->phase == 3 && reply.magic->caster >= 0)
    {
        claim(uint32(reply.magic->caster), reply.magic->target);
        PushScene("skill", reply.magic->caster, reply.magic->skillId, reply.magic->target);
    }
    if (m_claims.size() > 512)
        std::erase_if(m_claims, [&](const auto& c) { return now - c.second.at > 10000; });
    if (reply.magic && reply.magic->phase == 4 && reply.magic->caster == int32(m_world.selfId))
    {
        if (reply.magic->failReason == -101)
            return; // SKILLMAGIC_FAIL_KILLFLYING gerçek hata değil
        // Sunucu büyüyü reddetti: tamamlama gönderilmez
        if (m_combat.castingSkill == reply.magic->skillId)
        {
            m_combat.castingSkill = 0;
            m_combat.completion.reset();
        }
        LOG_DEBUG("[{}] Skill {} başarısız (neden {})", GetName(), reply.magic->skillId, reply.magic->failReason);
        AssistantIntent failed;
        failed.kind = AssistantIntent::Kind::CastSkill;
        failed.skillId = reply.magic->skillId;
        failed.targetId = reply.magic->target;
        if (reply.magic->target != int32(m_world.selfId))
            m_assistant.OnIntentResult(failed, false, now);
    }
    if (reply.actorDied)
    {
        m_assistant.OnTargetLost(reply.actorDied, now);
        m_assistant.OnActorDied(reply.actorDied, now);
        // Hedef öldü: dünya hedefi zaten bıraktı (target.id -1); asistan aynı tick'te sıradakini seçer
        if (reply.targetDied && m_world.npcs.contains(reply.actorDied))
            ++m_extras.kills;
    }
    if (reply.died || reply.zoneChanged)
    {
        m_combat.castingSkill = 0;
        m_combat.completion.reset();
        m_combat.delayed.clear();
    }
    if (reply.zoneChanged)
        m_assistant.ResetRuntime();
}

void PlayerCharacter::TickAssistant(int64_t now)
{
    // WIZ_DEAD kaçırıldıysa ya da ölü girildiyse HP == 0 iken ölü durumunu zorla senkronla
    if (m_state.maxHp > 0 && m_state.hp <= 0 && !m_world.dead)
    {
        m_world.dead = true;
        StopMoving(false, "HP 0 (öldü)");
        m_gameClock.townDueAt = 0;
        SetStatus("Öldü", "warn");
        ++m_world.revision;
        LOG_WARN("[{}] HP 0 tespit edildi (WIZ_DEAD eksik); ölü durumuna geçildi", GetName());
    }
    else if (m_world.dead && m_state.hp > 0)
    {
        m_world.dead = false;
        SetStatus("Oyunda", "ok");
        ++m_world.revision;
    }
    if (!m_assistant.Working())
        return;
    TickGenie(now);
    const std::string before = m_assistant.Status();
    // Bu karakterin hedefi aynı Manager'daki parti üyelerine (lider modu) yayınlanır
    m_publicTarget = m_world.target.hpKnown && m_world.target.hp <= 0 ? -1 : m_world.target.id;
    const NpcActor* targetNpc = m_world.target.id > 0 && m_world.npcs.contains(uint32(m_world.target.id))
        ? &m_world.npcs.at(uint32(m_world.target.id)) : nullptr;
    AssistantContext context{m_state, m_world};
    context.now = now;
    context.moving = IsMoving();
    context.manualMoving = (m_motion.active || m_motion.pending) && m_motion.owner != "assistant";
    context.casting = m_combat.castingSkill != 0;
    context.basicReady = now >= m_combat.nextBasicAt;
    context.attackRange = AttackRange(targetNpc);
    if (m_captcha.active)
        context.pausedFor = "captcha çözülüyor";
    else if (m_trip.active)
        context.pausedFor = "hizmet gezisi";
    else if (LootBusy() && !m_assistant.Profile().attack.ksMode)
        context.pausedFor = "loot topluyor";
    context.skillReady = [this, now](uint32 id) { return SkillReady(id, now); };
    context.readyAt = [this](uint32 id) {
        auto it = m_combat.readyAt.find(id);
        return it == m_combat.readyAt.end() ? int64_t(0) : it->second;
    };
    context.sitting = m_combat.sitting;
    context.leaderTarget = -1;
    context.claimedByOther = [this, now](uint32 npcId) {
        const auto it = m_claims.find(npcId);
        if (it == m_claims.end() || now - it->second.at > 10000)
            return false;
        for (const auto& member : m_social.Party())
            if (member.id == it->second.attacker)
                return false; // parti üyesinin yaratığı paylaşılır
        return true;
    };
    for (const auto& member : m_social.Party())
    {
        AssistantContext::Member m{member.id, member.name, member.hp, member.maxHp, member.leader, false, {}, member.effects};
        if (member.id == m_world.selfId)
        {
            m.visible = true;
            m.pos = m_world.pos;
            m.hp = m_state.hp;
            m.maxHp = m_state.maxHp;
        }
        else if (auto user = m_world.users.find(member.id); user != m_world.users.end())
        {
            m.visible = true;
            m.pos = user->second.pos;
        }
        else if (member.leader && m_peerPos)
        {
            if (auto peerPos = m_peerPos(member.name, m_world.zone))
            {
                m.visible = true;
                m.pos = *peerPos;
            }
        }
        if (m.leader && m.id != m_world.selfId)
        {
            if (m_peerTarget)
                context.leaderTarget = m_peerTarget(member.name);
            if (m_peerTrip && m_peerTrip(member.name))
                context.leaderOnTrip = true;
        }
        context.party.push_back(std::move(m));
    }
    if (context.leaderTarget <= 0 && m_combat.externalLeaderTarget > 0 && now <= m_combat.externalLeaderTargetUntil)
        context.leaderTarget = m_combat.externalLeaderTarget;
    if (!context.leaderOnTrip && m_combat.externalLeaderOnTrip && now <= m_combat.externalLeaderOnTripUntil)
        context.leaderOnTrip = true;
    context.bestHealSkill = [this, now]() {
        // Sınıfın kullanılabilir en güçlü dosta iyileştirmesi (3. tür, pozitif etki)
        uint32 best = 0;
        int strongest = 0;
        for (const auto& [id, skill] : GameData::Get(m_world.isKo1298).skills)
        {
            if (id / 1000 != uint32(m_state.classId) || !skill.HasType(3) || skill.startDamage <= 0)
                continue;
            const auto rule = ClassifySkillTarget(skill.target);
            if ((rule != SkillTargetRule::Friendly && rule != SkillTargetRule::Party) || !SkillReady(id, now))
                continue;
            if (skill.startDamage > strongest)
            {
                strongest = skill.startDamage;
                best = id;
            }
        }
        return best;
    };
    context.healLadderSkill = [this, now](uint32 ceilingSkill) {
        // Seçili tavan skill'den büyük olmamak şartıyla MP'nin yettiği en güçlü tekli heal (1298: 545->536->527->518->509->500)
        const uint32 cls = uint32(m_state.classId);
        const uint32 ceilingSuffix = ceilingSkill ? (ceilingSkill % 1000) : 545u;
        static constexpr uint32 kPriestLadder[] = {545, 536, 527, 518, 509, 500};
        for (uint32 suffix : kPriestLadder)
        {
            if (suffix > ceilingSuffix)
                continue;
            const uint32 cand = cls * 1000 + suffix;
            if (GameData::Get(m_world.isKo1298).FindSkill(cand) && SkillReady(cand, now))
                return cand;
        }
        return uint32(0);
    };
    context.groupHealSkill = [this, now](uint32 preferredSkill) {
        if (preferredSkill && GameData::Get(m_world.isKo1298).FindSkill(preferredSkill) && SkillReady(preferredSkill, now))
            return preferredSkill;
        const uint32 cls = uint32(m_state.classId);
        // 1298 Priest grup heal: 557 (Group Massive Healing), 560 (Group Complete Healing)
        for (uint32 suffix : {557u, 560u})
        {
            const uint32 cand = cls * 1000 + suffix;
            if (GameData::Get(m_world.isKo1298).FindSkill(cand) && SkillReady(cand, now))
                return cand;
        }
        return uint32(0);
    };
    context.completeHealSkill = [this, now]() {
        const uint32 cand = uint32(m_state.classId) * 1000 + 554;
        return (GameData::Get(m_world.isKo1298).FindSkill(cand) && SkillReady(cand, now)) ? cand : uint32(0);
    };
    context.partyCureSkill = [this, now]() {
        // 1298 Priest Bless of God (Parti Cure: suffix 671)
        const uint32 cand = uint32(m_state.classId) * 1000 + 671;
        return (GameData::Get(m_world.isKo1298).FindSkill(cand) && SkillReady(cand, now)) ? cand : uint32(0);
    };
    context.selfEffects = SelfEffects();
    context.cureSkill = [this, now](uint8 effects) { return CureSkillFor(effects, now); };
    context.itemReady = [this, now](uint32 itemId) {
        const SkillRow* skill = GameData::Get(m_world.isKo1298).ItemSkill(itemId);
        if (!skill)
            return false;
        auto it = m_combat.readyAt.find(skill->id);
        return it == m_combat.readyAt.end() || it->second <= now;
    };

    using Kind = AssistantIntent::Kind;
    auto execute = [&](const AssistantIntent& intent) {
    std::string error;
    switch (intent.kind)
    {
    case Kind::None:
        break;
    case Kind::Respawn:
        SendGame(MakeRespawnPacket());
        break;
    case Kind::UseItem:
        error = UseItem(intent.itemId);
        break;
    case Kind::CastSkill:
        error = intent.aim ? CastSkill(intent.skillId, -1, &intent.position) : CastSkill(intent.skillId, intent.targetId);
        break;
    case Kind::SelectTarget:
        if (intent.force && m_world.target.id == intent.targetId)
            m_world.target = {}; // HP yanıtı gelmedi: aynı hedef yeniden istenir
        error = SelectTarget(intent.targetId);
        break;
    case Kind::BasicAttack:
        error = BasicAttack(uint32(intent.targetId));
        break;
    case Kind::StopMoving:
        StopMoving(true, "asistan");
        break;
    case Kind::Sit:
    case Kind::Stand:
    {
        // WIZ_STATE_CHANGE [1][u16 2 otur / 1 kalk][u32 0]
        const bool sit = intent.kind == Kind::Sit;
        if (IsMoving())
            StopMoving(true, "otur");
        SendGame(MakeSitPacket(sit, m_world.isKo1298));
        m_combat.sitting = sit;
        break;
    }
    case Kind::Chat:
        // Parti sohbeti (partide değilse gönderilmez)
        if (!m_social.Party().empty())
            SendGame(MakeChatPacket(3, intent.text));
        break;
    case Kind::MoveTo:
        MoveTo(intent.position, "assistant", [this, intent](bool arrived, const std::string& reason) {
            // Rota bulunamadıysa hedef bir süre atlanır; yeni hedefe geçişte iptal başarısızlık sayılmaz
            if (!arrived && reason.rfind("NAV_", 0) == 0)
                m_assistant.OnIntentResult(intent, false, SteadyMs());
        });
        break;
    }
    if (!error.empty())
    {
        LOG_DEBUG("[{}] Asistan: {} başarısız: {}", GetName(), intent.reason, error);
        m_assistant.OnIntentResult(intent, false, now);
    }
    return error;
    };
    const AssistantIntent intent = m_assistant.Decide(context);
    const std::string error = execute(intent);
    // Hedef seçimi ve durma anlık işlerdir: aynı tick'te ikinci karar (saldırı / yaklaşma) beklemeden yürütülür
    if (error.empty() && (intent.kind == Kind::SelectTarget || intent.kind == Kind::StopMoving))
    {
        context.moving = IsMoving();
        context.casting = m_combat.castingSkill != 0;
        context.basicReady = SteadyMs() >= m_combat.nextBasicAt;
        const NpcActor* next = m_world.target.id > 0 && m_world.npcs.contains(uint32(m_world.target.id)) ? &m_world.npcs.at(uint32(m_world.target.id)) : nullptr;
        context.attackRange = AttackRange(next);
        const AssistantIntent follow = m_assistant.Decide(context);
        if (follow.kind == Kind::CastSkill || follow.kind == Kind::BasicAttack || follow.kind == Kind::MoveTo)
            execute(follow);
    }
    if (m_assistant.Status() != before)
        ++m_world.revision;
}

nlohmann::json PlayerCharacter::CombatJson() const
{
    nlohmann::json combat = {{"casting", m_combat.castingSkill}};
    if (m_combat.castingSkill)
        if (const SkillRow* skill = GameData::Get(m_world.isKo1298).FindSkill(m_combat.castingSkill))
            combat["castingName"] = skill->name;
    auto assistant = m_assistant.ToJson();
    assistant.erase("profile"); // profil yalnızca ayrıntıda (player.world)
    // Envanterdeki HP / MP iksirleri (Web'de iksir seçimi): aynı eşya tek satırda, toplam adetle
    nlohmann::json potions = {{"hp", nlohmann::json::array()}, {"mp", nlohmann::json::array()}};
    std::map<uint32, int> counts;
    for (const auto& slot : m_state.inventory)
        if (slot.id)
            counts[slot.id] += std::max<int>(1, slot.count);
    for (const auto& [id, count] : counts)
    {
        const ItemBasicRow* basic = GameData::Get(m_world.isKo1298).FindItemBasic(id);
        const SkillRow* skill = GameData::Get(m_world.isKo1298).ItemSkill(id);
        if (!basic || !skill || (basic->consumable != 1 && basic->consumable != 2))
            continue;
        potions[basic->consumable == 1 ? "hp" : "mp"].push_back(
            {{"id", id}, {"name", basic->name}, {"count", count}, {"amount", std::max(0, skill->startDamage)}});
    }
    return {{"combat", std::move(combat)}, {"assistant", std::move(assistant)}, {"potions", std::move(potions)}};
}

nlohmann::json PlayerCharacter::SkillBlocksJson() const
{
    // Sınıf skill'lerinden kullanılamayanlar ve nedeni (Web: karartılır). Yalnızca ayrıntıda (player.world) hesaplanır.
    nlohmann::json blocked = nlohmann::json::object();
    if (m_state.classId > 0)
        for (const auto& [id, skill] : GameData::Get(m_world.isKo1298).skills)
            if (id / 1000 == uint32(m_state.classId))
                if (const std::string reason = SkillBlocker(m_state, skill); !reason.empty())
                    blocked[std::to_string(id)] = reason;
    return blocked;
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

namespace
{
void Throw(const std::string& error)
{
    if (!error.empty())
        throw std::runtime_error(error);
}

uint32 RequireId(const nlohmann::json& args, const char* key)
{
    const auto v = args.value(key, nlohmann::json());
    if (!v.is_number_integer() || v.get<int64_t>() <= 0 || v.get<int64_t>() > UINT32_MAX)
        throw std::runtime_error(std::format("{} pozitif sayı olmalı", key));
    return v.get<uint32>();
}
} // namespace

nlohmann::json PlayerCharacter::ActionSkillUse(const nlohmann::json& args)
{
    const uint32 id = RequireId(args, "id");
    const int32 target = args.contains("target") ? int32(RequireId(args, "target")) : m_world.target.id;
    if (args.contains("x") && args.contains("z"))
    {
        const Position aim{args["x"].get<float>(), m_world.pos.y, args["z"].get<float>()};
        Throw(CastSkill(id, target, &aim));
    }
    else
        Throw(CastSkill(id, target));
    return {{"casting", m_combat.castingSkill}};
}

nlohmann::json PlayerCharacter::ActionItemUse(const nlohmann::json& args)
{
    Throw(UseItem(RequireId(args, "id")));
    return {{"used", true}};
}

nlohmann::json PlayerCharacter::ActionAttackBasic(const nlohmann::json& args)
{
    const uint32 target = args.contains("target") ? RequireId(args, "target") : uint32(std::max(0, m_world.target.id));
    Throw(BasicAttack(target));
    return {{"attacked", target}};
}

nlohmann::json PlayerCharacter::ActionAssistantConfigure(const nlohmann::json& args)
{
    const auto profile = args.value("profile", nlohmann::json::object());
    m_assistant.Configure(AssistantProfile::FromJson(profile));
    ++m_world.revision;
    return m_assistant.ToJson();
}

nlohmann::json PlayerCharacter::ActionAssistantStart(const nlohmann::json&)
{
    // Bot başlat yalnız saldırıdır: saldırı ayarı açık olmalı (iksir, buff, loot Aktif / Pasif ile ayrı çalışır)
    if (!m_assistant.Profile().attack.enabled)
        throw std::runtime_error("Saldırı kapalı (Otomasyon -> Savaş -> Atak: Saldır)");
    m_assistant.Start(m_world.pos);
    ++m_world.revision;
    LOG_INFO("[{}] Asistan başladı", GetName());
    return m_assistant.ToJson();
}

uint8 PlayerCharacter::SelfEffects() const
{
    uint8 effects = m_extras.zoneEffects;
    for (const auto& m : m_social.Party())
        if (m.id == m_world.selfId)
            effects |= m.effects;
    return effects;
}

uint32 PlayerCharacter::CureSkillFor(uint8 effects, int64_t now) const
{
    // Etkiyi kaldıran, sınıfın kullanılabilir dosta cure skill'i (en düşük seviye yeterli)
    uint32 best = 0;
    int level = INT32_MAX;
    for (const auto& [id, skill] : GameData::Get(m_world.isKo1298).skills)
    {
        if (id / 1000 != uint32(m_state.classId) || !CureNeeded(skill.cureType, effects))
            continue;
        const auto rule = ClassifySkillTarget(skill.target);
        if ((rule != SkillTargetRule::Friendly && rule != SkillTargetRule::Party && rule != SkillTargetRule::Self) || !SkillReady(id, now))
            continue;
        if (skill.needLevel < level)
        {
            level = skill.needLevel;
            best = id;
        }
    }
    return best;
}

void PlayerCharacter::TickGenie(int64_t now)
{
    // Asistan Genie modunda: Genie çalışmıyorsa (ölü değilken) başlatılır; puan yoksa şarj eşyası kullanılır
    if (m_world.isKo1298 || !m_assistant.Profile().useGenie || !m_assistant.Running() || m_world.dead || m_extras.genieActive || now < m_extras.nextGenieAt)
        return;
    m_extras.nextGenieAt = now + 5000;
    try
    {
        if (m_extras.geniePoints == 0)
        {
            ActionGenie({{"mode", "charge"}});
            m_extras.genieStatus = "Genie şarj ediliyor";
        }
        else
        {
            ActionGenie({{"mode", "start"}});
            m_extras.genieStatus = "Genie başlatılıyor";
        }
    }
    catch (const std::exception& ex)
    {
        m_extras.genieStatus = ex.what();
        m_extras.nextGenieAt = now + 30000;
    }
}

nlohmann::json PlayerCharacter::ActionAssistantStop(const nlohmann::json&)
{
    if (!m_world.isKo1298 && m_assistant.Profile().useGenie && m_extras.genieActive)
        try
        {
            ActionGenie({{"mode", "stop"}});
        }
        catch (const std::exception&)
        {
        }
    m_assistant.Stop();
    if (m_motion.owner == "assistant")
        StopMoving(true, "asistan durdu");
    ++m_world.revision;
    LOG_INFO("[{}] Asistan durdu", GetName());
    return m_assistant.ToJson();
}

nlohmann::json PlayerCharacter::ActionAssistantLeaderTarget(const nlohmann::json& args)
{
    const int32 targetId = args.value("targetId", -1);
    const int64_t ttlMs = std::clamp<int64_t>(args.value("ttlMs", 8000), 1000, 30000);
    const int64_t now = SteadyMs();
    m_combat.externalLeaderTarget = targetId;
    m_combat.externalLeaderTargetUntil = targetId > 0 ? now + ttlMs : 0;
    if (args.contains("onTrip"))
    {
        m_combat.externalLeaderOnTrip = args.value("onTrip", false);
        m_combat.externalLeaderOnTripUntil = m_combat.externalLeaderOnTrip ? now + ttlMs : 0;
    }
    return {{"targetId", m_combat.externalLeaderTarget}, {"onTrip", m_combat.externalLeaderOnTrip}};
}

// Buff iptali (istemcide buff ikonuna çift tık): 31 06 [skill u32][self i32][self i32][0 x6 i32] (eski ebApp NativeBuffs)
nlohmann::json PlayerCharacter::ActionBuffCancel(const nlohmann::json& args)
{
    const uint32 skillId = args.value("skillId", 0u);
    if (!skillId)
        throw std::runtime_error("skillId gerekli");
    if (!m_world.selfId)
        throw std::runtime_error("Karakter kimliği henüz bilinmiyor");
    const bool active = std::any_of(m_world.buffs.begin(), m_world.buffs.end(), [&](const auto& b) { return b.second.skillId == skillId; });
    if (!active)
        throw std::runtime_error(std::format("Bu buff üzerinde değil: {}", skillId));
    const int32 self = int32(m_world.selfId);
    if (m_world.isKo1298)
        SendGame(MakeMagicPacket(0x06, skillId, self, self, {}, 0, true));
    else
    {
        Packet p(uint8(0x31));
        p << uint8(0x06) << skillId << self << self;
        for (int i = 0; i < 6; ++i)
            p << int32(0);
        SendGame(p);
    }
    LOG_INFO("[{}] Buff iptali gönderildi: {}", GetName(), skillId);
    return {{"sent", true}, {"skillId", skillId}};
}
