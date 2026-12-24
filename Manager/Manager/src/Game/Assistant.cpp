#include "Game/Assistant.h"
#include "Data/GameData.h"
#include "Game/Combat.h"
#include "Game/Social.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
constexpr int64_t kRespawnDelayMs = 3000;   // ölünce yeniden doğmadan önce bekleme
constexpr int64_t kPotionIntervalMs = 2000; // aynı şeride (HP/MP) iki iksir arası
constexpr int64_t kIgnoreMs = 15000;        // başarısız hedef bu süre atlanır
constexpr float kReapproach = 1.5f;         // hedef bu kadar kayınca yaklaşma yenilenir
constexpr float kCenterSlack = 5.f;         // merkezden bu kadar uzaktaysa dönülür
constexpr int64_t kHpWaitMs = 1500;         // hedef HP yanıtı bu kadar gelmezse hedef yeniden seçilir
constexpr int kHpRetries = 2;               // yeniden seçimden sonra da gelmezse hedef bırakılır
constexpr int kApproachStuck = 3;           // art arda bu kadar yaklaşmada mesafe azalmazsa hedef bırakılır
constexpr int kFailLimit = 6;               // aynı hedefte art arda bu kadar skill / vuruş hatası olursa hedef bırakılır
constexpr int64_t kFailWindowMs = 10000;    // hata sayımı bu süre içinde art arda olanlar
constexpr int64_t kSkillPauseMs = 1500;     // başarısız skill bu süre denenmez (diğer skill / vuruş sürer)

int Percent(int value, int max)
{
    return max > 0 ? int(int64_t(value) * 100 / max) : 100;
}

AssistantProfile::Potion ReadPotion(const nlohmann::json& j)
{
    AssistantProfile::Potion p;
    p.enabled = j.value("enabled", false);
    p.threshold = std::clamp(j.value("threshold", 50), 1, 99);
    p.itemId = j.value("itemId", 0u);
    return p;
}

nlohmann::json PotionJson(const AssistantProfile::Potion& p)
{
    return {{"enabled", p.enabled}, {"threshold", p.threshold}, {"itemId", p.itemId}};
}
} // namespace

AssistantProfile AssistantProfile::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        throw std::runtime_error("Profil nesne olmalı");
    AssistantProfile p;
    p.enabled = j.value("enabled", false);
    p.hp = ReadPotion(j.value("hp", nlohmann::json::object()));
    p.mp = ReadPotion(j.value("mp", nlohmann::json::object()));
    for (const auto& b : j.value("buffs", nlohmann::json::array()))
    {
        Buff buff{b.value("skillId", 0u), b.value("enabled", true)};
        if (!buff.skillId || (!GameData::Get().FindSkill(buff.skillId) && !GameData::Get(true).FindSkill(buff.skillId)))
            throw std::runtime_error("Bilinmeyen buff skill'i: " + std::to_string(buff.skillId));
        buff.mode = b.value("mode", buff.mode);
        if (buff.mode != "buff" && buff.mode != "hp" && buff.mode != "mp" && buff.mode != "interval")
            throw std::runtime_error("Skill modu buff, hp, mp veya interval olmalı");
        buff.threshold = std::clamp(b.value("threshold", buff.threshold), 1, 100);
        buff.intervalSeconds = std::clamp(b.value("intervalSeconds", buff.intervalSeconds), 1, 3600);
        if (p.buffs.size() < 64)
            p.buffs.push_back(buff);
    }
    const auto a = j.value("attack", nlohmann::json::object());
    p.attack.enabled = a.value("enabled", false);
    for (const auto& id : a.value("skillIds", nlohmann::json::array()))
    {
        const uint32 skill = id.get<uint32>();
        if (!GameData::Get().FindSkill(skill) && !GameData::Get(true).FindSkill(skill))
            throw std::runtime_error("Bilinmeyen atak skill'i: " + std::to_string(skill));
        p.attack.skillIds.push_back(skill);
    }
    for (const auto& id : a.value("debuffSkillIds", nlohmann::json::array()))
    {
        const uint32 skill = id.get<uint32>();
        if (skill && (GameData::Get().FindSkill(skill) || GameData::Get(true).FindSkill(skill)))
            p.attack.debuffSkillIds.push_back(skill);
    }
    p.attack.order = a.value("order", p.attack.order);
    if (p.attack.order != "configured" && p.attack.order != "round-robin" && p.attack.order != "longest-cooldown" && p.attack.order != "random")
        throw std::runtime_error("order configured, round-robin, longest-cooldown veya random olmalı");
    p.attack.selectionMode = a.value("selectionMode", p.attack.selectionMode);
    if (p.attack.selectionMode != "automatic" && p.attack.selectionMode != "manual" && p.attack.selectionMode != "leader")
        throw std::runtime_error("selectionMode automatic, manual veya leader olmalı");
    p.attack.skillIntervalMs = std::clamp(a.value("skillIntervalMs", p.attack.skillIntervalMs), 0, 10000);
    p.attack.basicAttack = a.value("basicAttack", p.attack.basicAttack);
    p.attack.basicIntervalMs = std::clamp(a.value("basicIntervalMs", p.attack.basicIntervalMs), 0, 60000);
    p.attack.approach = a.value("approach", p.attack.approach);
    p.attack.radius = std::clamp(a.value("radius", p.attack.radius), 3.f, 150.f);
    p.attack.monsterFilter = a.value("monsterFilter", p.attack.monsterFilter);
    p.attack.ksMode = a.value("ksMode", false);
    p.attack.kite = a.value("kite", false);
    p.attack.reposition = a.value("reposition", false);
    p.attack.spawnAoe = a.value("spawnAoe", false);
    p.attack.aoeMode = a.value("aoeMode", p.attack.aoeMode);
    if (p.attack.aoeMode != "target" && p.attack.aoeMode != "cluster")
        p.attack.aoeMode = "target";
    p.attack.aoeMinMobs = std::clamp(a.value("aoeMinMobs", p.attack.aoeMinMobs), 1, 30);
    p.attack.combo35 = a.value("combo35", false);
    p.attack.pvpEnabled = a.value("pvpEnabled", false);
    p.attack.pvpPriority = a.value("pvpPriority", p.attack.pvpPriority);
    if (p.attack.pvpPriority != "pvp_first" && p.attack.pvpPriority != "nearest" && p.attack.pvpPriority != "pvp_only")
        p.attack.pvpPriority = "pvp_first";
    for (const auto& row : a.value("points", nlohmann::json::array()))
    {
        if (!row.is_object() || p.attack.points.size() >= 16)
            continue;
        AssistantProfile::Attack::Point point{row.value("skillId", 0u), row.value("x", 0.f), row.value("z", 0.f)};
        const SkillRow* skill = GameData::Get().FindSkill(point.skillId) ? GameData::Get().FindSkill(point.skillId) : GameData::Get(true).FindSkill(point.skillId);
        if (!skill || ClassifySkillTarget(skill->target) != SkillTargetRule::GroundArea)
            throw std::runtime_error("Sabit nokta skill'i yere atılan bir skill olmalı: " + std::to_string(point.skillId));
        if (!std::isfinite(point.x) || !std::isfinite(point.z) || point.x < 0 || point.z < 0 || point.x > 6553 || point.z > 6553)
            throw std::runtime_error("Sabit nokta koordinatı geçersiz");
        p.attack.points.push_back(point);
    }
    if (p.attack.monsterFilter != "all" && p.attack.monsterFilter != "allow" && p.attack.monsterFilter != "deny")
        throw std::runtime_error("monsterFilter all, allow veya deny olmalı");
    for (const auto& id : a.value("monsterIds", nlohmann::json::array()))
        p.attack.monsterIds.push_back(id.get<uint16>());
    p.attack.returnToCenter = a.value("returnToCenter", p.attack.returnToCenter);
    p.attack.avoidSteal = a.value("avoidSteal", p.attack.avoidSteal);
    if (const auto r = a.value("rect", nlohmann::json()); r.is_array() && r.size() == 4)
    {
        const float x1 = r[0].get<float>(), z1 = r[1].get<float>(), x2 = r[2].get<float>(), z2 = r[3].get<float>();
        if (std::fabs(x2 - x1) < 2 || std::fabs(z2 - z1) < 2)
            throw std::runtime_error("Avlanma dikdörtgeni en az 2 x 2 m olmalı");
        p.attack.hasRect = true;
        p.attack.rect[0] = std::min(x1, x2);
        p.attack.rect[1] = std::min(z1, z2);
        p.attack.rect[2] = std::max(x1, x2);
        p.attack.rect[3] = std::max(z1, z2);
    }
    for (const auto& z : a.value("avoid", nlohmann::json::array()))
    {
        if (!z.is_object() || p.attack.avoid.size() >= 32)
            continue;
        p.attack.avoid.push_back({z.value("x", 0.f), z.value("z", 0.f), std::clamp(z.value("radius", 5.f), 1.f, 100.f)});
    }
    if (const auto c = a.value("center", nlohmann::json()); c.is_array() && c.size() >= 2)
    {
        p.attack.hasCenter = true;
        p.attack.center = {c[0].get<float>(), 1e30f, c[c.size() == 2 ? 1 : 2].get<float>()};
    }
    const auto d = j.value("death", nlohmann::json::object());
    p.death.respawn = d.value("respawn", p.death.respawn);
    p.death.returnToFarm = d.value("returnToFarm", p.death.returnToFarm);
    p.death.chat = d.value("chat", p.death.chat);
    p.death.chatText = d.value("chatText", p.death.chatText);
    if (p.death.chatText.empty() || p.death.chatText.size() > 256 || p.death.chatText.find_first_of("\r\n") != std::string::npos)
        throw std::runtime_error("Ölüm mesajı 1-256 bayt, tek satır olmalı");
    const auto m = j.value("minor", nlohmann::json::object());
    p.minor.enabled = m.value("enabled", false);
    p.minor.threshold = std::clamp(m.value("threshold", 70), 1, 99);
    p.minor.intervalMs = std::clamp(m.value("intervalMs", 1500), 500, 60000);
    const auto r = j.value("rest", nlohmann::json::object());
    p.rest.enabled = r.value("enabled", false);
    p.rest.hpBelow = std::clamp(r.value("hpBelow", 40), 1, 99);
    p.rest.mp = r.value("mp", false);
    p.rest.mpBelow = std::clamp(r.value("mpBelow", 30), 1, 99);
    p.rest.standAbove = std::clamp(r.value("standAbove", 90), std::max(p.rest.hpBelow, p.rest.mpBelow) + 1, 100);
    p.rest.idle = r.value("idle", false);
    p.rest.idleSeconds = std::clamp(r.value("idleSeconds", 3), 0, 3600);
    const auto pt = j.value("party", nlohmann::json::object());
    p.party.heal = pt.value("heal", false);
    p.party.healThreshold = std::clamp(pt.value("healThreshold", 60), 1, 99);
    p.party.healSkill = pt.value("healSkill", 0u);
    p.party.groupHeal = pt.value("groupHeal", true);
    p.party.groupHealSkill = pt.value("groupHealSkill", 0u);
    p.party.emergencyHeal = pt.value("emergencyHeal", true);
    // Web skill seçicisi {skillId, enabled} nesneleri gönderir; düz kimlik de kabul edilir
    for (const auto& b : pt.value("buffs", nlohmann::json::array()))
    {
        const uint32 id = b.is_object() ? b.value("skillId", 0u) : b.is_number_unsigned() ? b.get<uint32>() : 0;
        if (id && (!b.is_object() || b.value("enabled", true)) && (GameData::Get().FindSkill(id) || GameData::Get(true).FindSkill(id)))
            p.party.buffs.push_back(id);
    }
    p.party.buffRefreshSeconds = std::clamp(pt.value("buffRefreshSeconds", 0), 0, 3600);
    p.party.follow = pt.value("follow", false);
    p.party.followDistance = std::clamp(pt.value("followDistance", 4.f), 1.f, 30.f);
    p.party.followSpread = pt.value("followSpread", false);
    p.party.assist = pt.value("assist", false);
    p.party.cure = pt.value("cure", false);
    p.party.partyCure = pt.value("partyCure", true);
    for (const auto& row : pt.value("healMembers", nlohmann::json::array()))
    {
        if (!row.is_object() || p.party.healMembers.size() >= 8)
            continue;
        const std::string name = row.value("name", std::string());
        if (name.empty() || name.size() > 32)
            continue;
        p.party.healMembers.push_back({name, std::clamp(row.value("threshold", p.party.healThreshold), 1, 99)});
    }
    const auto sp = j.value("speedBooster", nlohmann::json::object());
    p.speed.enabled = sp.value("enabled", false);
    p.speed.percent = std::clamp(sp.value("percent", 25), 0, 100);
    const auto ae = j.value("autoEquip", nlohmann::json::object());
    p.autoEquip.enabled = ae.value("enabled", false);
    p.autoEquip.armor = ae.value("armor", true);
    p.autoEquip.weapons = ae.value("weapons", true);
    p.autoEquip.sameWeaponType = ae.value("sameWeaponType", true);
    p.useGenie = j.value("useGenie", false);
    return p;
}

nlohmann::json AssistantProfile::ToJson() const
{
    auto buffList = nlohmann::json::array();
    for (const auto& b : buffs)
        buffList.push_back({{"skillId", b.skillId}, {"enabled", b.enabled}, {"mode", b.mode}, {"threshold", b.threshold},
            {"intervalSeconds", b.intervalSeconds}});
    nlohmann::json a = {{"enabled", attack.enabled}, {"skillIds", attack.skillIds}, {"debuffSkillIds", attack.debuffSkillIds}, {"order", attack.order},
        {"skillIntervalMs", attack.skillIntervalMs}, {"basicAttack", attack.basicAttack}, {"basicIntervalMs", attack.basicIntervalMs},
        {"approach", attack.approach},
        {"radius", attack.radius}, {"monsterFilter", attack.monsterFilter}, {"monsterIds", attack.monsterIds},
        {"returnToCenter", attack.returnToCenter}, {"selectionMode", attack.selectionMode}, {"avoidSteal", attack.avoidSteal},
        {"ksMode", attack.ksMode}, {"kite", attack.kite}, {"reposition", attack.reposition}, {"spawnAoe", attack.spawnAoe},
        {"aoeMode", attack.aoeMode}, {"aoeMinMobs", attack.aoeMinMobs}, {"combo35", attack.combo35},
        {"pvpEnabled", attack.pvpEnabled}, {"pvpPriority", attack.pvpPriority}};
    auto points = nlohmann::json::array();
    for (const auto& pt : attack.points)
        points.push_back({{"skillId", pt.skillId}, {"x", pt.x}, {"z", pt.z}});
    a["points"] = std::move(points);
    auto healRows = nlohmann::json::array();
    for (const auto& h : party.healMembers)
        healRows.push_back({{"name", h.name}, {"threshold", h.threshold}});
    if (attack.hasCenter)
        a["center"] = {attack.center.x, attack.center.z};
    if (attack.hasRect)
        a["rect"] = {attack.rect[0], attack.rect[1], attack.rect[2], attack.rect[3]};
    auto zones = nlohmann::json::array();
    for (const auto& z : attack.avoid)
        zones.push_back({{"x", z.x}, {"z", z.z}, {"radius", z.radius}});
    a["avoid"] = std::move(zones);
    return {{"enabled", enabled}, {"hp", PotionJson(hp)}, {"mp", PotionJson(mp)}, {"buffs", std::move(buffList)},
        {"attack", std::move(a)},
        {"death", {{"respawn", death.respawn}, {"returnToFarm", death.returnToFarm}, {"chat", death.chat}, {"chatText", death.chatText}}},
        {"minor", {{"enabled", minor.enabled}, {"threshold", minor.threshold}, {"intervalMs", minor.intervalMs}}},
        {"rest", {{"enabled", rest.enabled}, {"hpBelow", rest.hpBelow}, {"mp", rest.mp}, {"mpBelow", rest.mpBelow},
                     {"standAbove", rest.standAbove}, {"idle", rest.idle}, {"idleSeconds", rest.idleSeconds}}},
        {"party", {{"heal", party.heal}, {"healThreshold", party.healThreshold}, {"healSkill", party.healSkill},
                      {"groupHeal", party.groupHeal}, {"groupHealSkill", party.groupHealSkill}, {"emergencyHeal", party.emergencyHeal},
                      {"buffs", party.buffs}, {"buffRefreshSeconds", party.buffRefreshSeconds},
                      {"follow", party.follow}, {"followDistance", party.followDistance}, {"followSpread", party.followSpread},
                      {"assist", party.assist}, {"cure", party.cure}, {"partyCure", party.partyCure}, {"healMembers", std::move(healRows)}}},
        {"speedBooster", {{"enabled", speed.enabled}, {"percent", speed.percent}}},
        {"autoEquip", {{"enabled", autoEquip.enabled}, {"armor", autoEquip.armor},
                       {"weapons", autoEquip.weapons}, {"sameWeaponType", autoEquip.sameWeaponType}}},
        {"useGenie", useGenie}};
}

void Assistant::Configure(AssistantProfile profile)
{
    m_profile = std::move(profile);
    if (m_profile.attack.hasRect)
        m_center = {(m_profile.attack.rect[0] + m_profile.attack.rect[2]) / 2, 1e30f, (m_profile.attack.rect[1] + m_profile.attack.rect[3]) / 2};
    else if (m_profile.attack.hasCenter)
        m_center = m_profile.attack.center;
    m_ignored.clear();
}

void Assistant::Start(const Position& here)
{
    m_running = true;
    if (!m_profile.attack.hasCenter && !m_profile.attack.hasRect)
        m_center = here;
    m_status = "başladı";
    ResetRuntime();
}

void Assistant::Stop()
{
    m_running = false;
    m_status = "kapalı";
    ResetRuntime();
}

void Assistant::ResetRuntime()
{
    m_deadSince = 0;
    m_returnAfterRespawn = false;
    m_lastAtkSkillId = 0;
    m_lastSkillAt = 0;
    m_potionAt[0] = m_potionAt[1] = 0;
    m_approachTarget = -1;
    m_ignored.clear();
    m_minorAt = 0;
    m_partyBuffUntil.clear();
    m_partyHealLock.clear();
    m_partyCureLock.clear();
    m_mobDebuffUntil.clear();
    m_spreadInit = false;
    m_spreadNextAt = 0;
    m_selfSkillAt.clear();
    m_lastBasicAt = 0;
    m_sitReason.clear();
    m_idleSince = 0;
    m_deathChatPending = false;
    m_deathChatWaitUntil = 0;
    m_spawns.clear();
    m_kiteAt = m_kiteStopAt = 0;
    m_engaged = false;
    m_approachLastDist = 0;
    m_approachStuck = 0;
    m_hpWaitTarget = -1;
    m_hpWaitSince = 0;
    m_hpRetries = 0;
    m_skillPause.clear();
    m_failTarget = -1;
    m_failCount = 0;
    m_failSince = 0;
}

bool Assistant::Ignored(uint32 id, int64_t now) const
{
    const auto it = m_ignored.find(id);
    return it != m_ignored.end() && it->second > now;
}

bool Assistant::SkillTimeOk(int64_t now) const
{
    return m_profile.attack.ksMode || now - m_lastSkillAt >= m_profile.attack.skillIntervalMs;
}

float Assistant::AttackReach(const AssistantContext& c) const
{
    float reach = 0;
    for (uint32 id : m_profile.attack.skillIds)
        if (const SkillRow* skill = GameData::Get(c.world.isKo1298).FindSkill(id); skill && skill->validDistance > 0)
            reach = std::max(reach, float(skill->validDistance));
    return reach > 0 ? reach : c.attackRange;
}

void Assistant::OnActorDied(uint32 npcId, int64_t now)
{
    m_mobDebuffUntil.erase(npcId);
    if (auto it = m_spawns.find(npcId); it != m_spawns.end() && it->second.alive)
    {
        it->second.alive = false;
        it->second.deathAt = now;
        it->second.reserved = false;
        it->second.attempts = 0;
    }
}

void Assistant::OnPartyHpUpdate(uint32 memberId, int hp, int64_t)
{
    m_partyHealLock.erase(memberId);
    if (hp <= 0)
    {
        m_partyCureLock.erase(memberId);
        std::erase_if(m_partyBuffUntil, [&](const auto& e) { return e.first.second == memberId; });
    }
}

void Assistant::OnPartyStatusClear(uint32 memberId)
{
    m_partyCureLock.erase(memberId);
}

void Assistant::OnMagicEvent(const MagicEvent& e, uint32 selfId, bool isKo1298, int64_t now)
{
    // Aşama 5: kendi buff'ımız bitti veya Malice/Parasite/Nullify ile silindi -> anında yenilemeye izin ver
    if (e.phase == 5 && e.buffType > 0)
    {
        std::erase_if(m_partyBuffUntil, [&](const auto& entry) {
            if (entry.first.second != selfId)
                return false;
            const SkillRow* sk = GameData::Get(isKo1298).FindSkill(entry.first.first);
            return sk && uint8(sk->buffType) == e.buffType;
        });
        return;
    }
    if (e.caster < 0 || uint32(e.caster) != selfId)
        return;

    const uint32 suffix = e.skillId % 1000;
    const SkillRow* skill = GameData::Get(isKo1298).FindSkill(e.skillId);
    const bool isCure = (skill && (skill->cureType == 1 || skill->cureType == 2)) || suffix == 525 || suffix == 535 || suffix == 671;
    const bool isHeal = skill && skill->HasType(3) && skill->startDamage > 0;
    const bool isPartyBuff = std::find(m_profile.party.buffs.begin(), m_profile.party.buffs.end(), e.skillId) != m_profile.party.buffs.end();
    const bool isDebuff = std::find(m_profile.attack.debuffSkillIds.begin(), m_profile.attack.debuffSkillIds.end(), e.skillId) != m_profile.attack.debuffSkillIds.end();

    if (e.phase == 3)
    {
        if (isHeal)
        {
            if (e.target < 0)
                m_partyHealLock.clear();
            else
                m_partyHealLock.erase(uint32(e.target));
        }
        if (isCure)
        {
            if (e.target < 0)
                m_partyCureLock.clear();
            else
                m_partyCureLock.erase(uint32(e.target));
        }
        if (isPartyBuff && e.target >= 0)
        {
            const bool applied = !isKo1298 || e.data1 == 1;
            if (applied)
            {
                const int64_t durSec = m_profile.party.buffRefreshSeconds > 0
                    ? m_profile.party.buffRefreshSeconds
                    : (e.data3 > 0 ? e.data3 : (skill && skill->buffDuration > 0 ? skill->buffDuration : 600));
                m_partyBuffUntil[{e.skillId, uint32(e.target)}] = now + durSec * 1000ll;
            }
        }
        if (isDebuff && e.target > 0)
        {
            // d1 == 1: debuff tuttu -> süresi boyunca tekrar atma; tutmadı (resist) -> 3 sn sonra tekrar dene
            const bool landed = !isKo1298 || e.data1 == 1;
            const int64_t waitMs = landed
                ? ((e.data3 > 0 ? e.data3 : (skill && skill->buffDuration > 0 ? skill->buffDuration : 60)) * 1000ll)
                : 3000ll;
            m_mobDebuffUntil[uint32(e.target)][e.skillId] = now + waitMs;
        }
        return;
    }

    if (e.phase == 4)
    {
        if (e.failReason == -101) // SKILLMAGIC_FAIL_KILLFLYING gerçek hata değil
            return;
        if (isHeal)
        {
            if (e.target < 0)
                m_partyHealLock.clear();
            else
                m_partyHealLock.erase(uint32(e.target));
        }
        if (isCure)
        {
            if (e.target < 0)
                m_partyCureLock.clear();
            else
                m_partyCureLock.erase(uint32(e.target));
        }
        if (isPartyBuff && e.target >= 0)
        {
            // FAIL_DETAIL_SAME_EFFECT (3) veya SKILLMAGIC_FAIL_NOEFFECT (-103): hedefte buff zaten aktif
            if (e.data4 == 3 || e.failReason == -103)
            {
                const int64_t waitMs = (uint32(e.target) == selfId)
                    ? ((skill && skill->buffDuration > 0 ? skill->buffDuration : 600) * 1000ll)
                    : 30000ll;
                m_partyBuffUntil[{e.skillId, uint32(e.target)}] = now + waitMs;
            }
            else if (e.failReason == -100 || e.failReason == -105)
            {
                m_partyBuffUntil[{e.skillId, uint32(e.target)}] = now + 3000ll;
            }
        }
    }
}

void Assistant::ObserveSpawns(const AssistantContext& c)
{
    for (const auto& [id, npc] : c.world.npcs)
    {
        if (!Allowed(npc) || !InFarmArea(npc.pos))
            continue;
        auto [it, created] = m_spawns.try_emplace(id);
        SpawnRow& row = it->second;
        if (!created && !row.alive && !npc.dead)
        {
            // Yeniden doğdu: ölümden bu yana geçen süre bir örnek (0.2 sn - 1 saat)
            const int64_t span = c.now - row.deathAt;
            if (row.deathAt && span >= 200 && span <= 3600000)
            {
                row.respawns.push_back(span);
                if (row.respawns.size() > 12)
                    row.respawns.pop_front();
            }
            row.births.push_back(npc.pos);
            if (row.births.size() > 12)
                row.births.pop_front();
            row.alive = true;
            row.reserved = false;
            row.attempts = 0;
        }
        if (npc.dead && row.alive)
        {
            row.alive = false;
            row.deathAt = c.now;
        }
        if (!npc.dead)
            row.pos = npc.pos;
        row.seenAt = c.now;
    }
    if (m_spawns.size() > 512)
        std::erase_if(m_spawns, [&](const auto& e) { return c.now - e.second.seenAt > 600000; });
}

float Assistant::Distance(const Position& a, const Position& b) const
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

bool Assistant::InHuntArea(const NpcActor& npc, const AssistantContext& context, float slack, bool checkClaim) const
{
    const auto& a = m_profile.attack;
    if (a.hasRect)
    {
        if (npc.pos.x < a.rect[0] - slack || npc.pos.x > a.rect[2] + slack || npc.pos.z < a.rect[1] - slack || npc.pos.z > a.rect[3] + slack)
            return false;
    }
    else if (Distance(npc.pos, m_center) > a.radius + slack)
        return false;
    for (const auto& z : a.avoid)
        if (std::hypot(npc.pos.x - z.x, npc.pos.z - z.z) <= z.radius)
            return false;
    return !(checkClaim && a.avoidSteal && context.claimedByOther && context.claimedByOther(npc.id));
}

bool Assistant::SkillPaused(uint32 skillId, int64_t now) const
{
    const auto it = m_skillPause.find(skillId);
    return it != m_skillPause.end() && it->second > now;
}

bool Assistant::InFarmArea(const Position& pos) const
{
    const auto& a = m_profile.attack;
    if (a.hasRect ? (pos.x < a.rect[0] || pos.x > a.rect[2] || pos.z < a.rect[1] || pos.z > a.rect[3]) : Distance(pos, m_center) > a.radius)
        return false;
    for (const auto& z : a.avoid)
        if (std::hypot(pos.x - z.x, pos.z - z.z) <= z.radius)
            return false;
    return true;
}

bool Assistant::Allowed(const NpcActor& npc) const
{
    if (!npc.IsMonster())
        return false;
    const auto& ids = m_profile.attack.monsterIds;
    const bool listed = std::find(ids.begin(), ids.end(), npc.ssid) != ids.end();
    if (m_profile.attack.monsterFilter == "allow")
        return listed;
    if (m_profile.attack.monsterFilter == "deny")
        return !listed;
    return true;
}

uint32 Assistant::PickPotion(const CharacterState& self, int consumableType, uint32 preferred, const AssistantContext& context) const
{
    // Tercih edilen iksir envanterdeyse o; yoksa eksik can/mana miktarına (deficit) göre
    // israf etmeyen en büyük uygun pot seçilir (hepsi büyükse en küçük pota düşer).
    const int deficit = (consumableType == 1)
        ? std::max(0, self.maxHp - self.hp)
        : std::max(0, self.maxMp - self.mp);
    const int fitLimit = int(deficit * 1.15);

    uint32 bestFit = 0;
    int bestFitHeal = 0;
    uint32 smallest = 0;
    int smallestHeal = 0;
    for (const auto& slot : self.inventory)
    {
        if (!slot.id || slot.count <= 0)
            continue;
        if (preferred && slot.id == preferred)
            return context.itemReady(slot.id) ? slot.id : 0;
        const ItemBasicRow* basic = GameData::Get(self.isKo1298).FindItemBasic(slot.id);
        const SkillRow* skill = GameData::Get(self.isKo1298).ItemSkill(slot.id);
        if (!basic || !skill || basic->consumable != consumableType || !context.itemReady(slot.id))
            continue;
        const int heal = std::max(1, skill->startDamage);
        if (!smallest || heal < smallestHeal)
        {
            smallest = slot.id;
            smallestHeal = heal;
        }
        if (heal <= fitLimit && (!bestFit || heal > bestFitHeal))
        {
            bestFit = slot.id;
            bestFitHeal = heal;
        }
    }
    return preferred ? 0 : (bestFit ? bestFit : smallest);
}

bool Assistant::PvpZoneActive(const AssistantContext& context) const
{
    // 0x5E sub=1: zoneAbility == 0 (Moradon/EMC/Luferson/Eslant) -> PvP kapalı; > 0 -> PvP bölgesi
    return m_profile.attack.pvpEnabled && context.world.zoneAbility > 0;
}

bool Assistant::IsHostileUser(const UserActor& u, const AssistantContext& context, float slack) const
{
    if (u.id == context.world.selfId || u.dead || u.blinking || u.invisible)
        return false;
    if (u.nation == 0 || context.self.nation == 0 || u.nation == context.self.nation)
        return false;
    if (Ignored(u.id, context.now))
        return false;
    const auto& a = m_profile.attack;
    if (a.hasRect)
    {
        if (u.pos.x < a.rect[0] - slack || u.pos.x > a.rect[2] + slack || u.pos.z < a.rect[1] - slack || u.pos.z > a.rect[3] + slack)
            return false;
    }
    else if (Distance(u.pos, m_center) > a.radius + slack)
        return false;
    for (const auto& z : a.avoid)
        if (std::hypot(u.pos.x - z.x, u.pos.z - z.z) <= z.radius)
            return false;
    return true;
}

int32 Assistant::PickEnemyPlayer(const AssistantContext& context, float* outDist) const
{
    int32 best = -1;
    float nearest = 1e30f;
    for (const auto& [id, user] : context.world.users)
    {
        if (!IsHostileUser(user, context))
            continue;
        const float d = Distance(user.pos, context.world.pos);
        if (d < nearest)
        {
            nearest = d;
            best = int32(id);
        }
    }
    if (outDist)
        *outDist = nearest;
    return best;
}

int32 Assistant::PickTarget(const AssistantContext& context) const
{
    const bool pvpOn = PvpZoneActive(context);
    float pvpDist = 1e30f;
    const int32 pvpBest = pvpOn ? PickEnemyPlayer(context, &pvpDist) : -1;
    if (pvpOn && m_profile.attack.pvpPriority == "pvp_only")
        return pvpBest;
    if (pvpOn && m_profile.attack.pvpPriority == "pvp_first" && pvpBest >= 0)
        return pvpBest;

    int32 best = -1;
    float nearest = 1e30f;
    for (const auto& [id, npc] : context.world.npcs)
    {
        if (!Allowed(npc) || npc.dead)
            continue;
        if (auto it = m_ignored.find(id); it != m_ignored.end() && it->second > context.now)
            continue;
        if (!InHuntArea(npc, context))
            continue;
        const float d = Distance(npc.pos, context.world.pos);
        if (d < nearest)
        {
            nearest = d;
            best = int32(id);
        }
    }
    if (pvpOn && m_profile.attack.pvpPriority == "nearest" && pvpBest >= 0 && (best < 0 || pvpDist < nearest))
        return pvpBest;
    return best;
}

std::optional<Position> Assistant::ComputeClusterAoe(const SkillRow& skill, const AssistantContext& c) const
{
    const float maxRange = std::max(1.f, float(skill.validDistance > 0 ? skill.validDistance : 25)) - 0.5f;
    constexpr float rad = 15.f; // standart 1298 Nova / Meteor alan yarıçapı (m)
    const int minMobs = std::max(1, m_profile.attack.aoeMinMobs);
    std::vector<const NpcActor*> mobs;
    for (const auto& [id, n] : c.world.npcs)
        if (Allowed(n) && !n.dead && InHuntArea(n, c, 0, false) && !Ignored(id, c.now))
            mobs.push_back(&n);
    if (int(mobs.size()) < minMobs)
        return std::nullopt;

    int bestCount = 0;
    Position bestCenter{};
    for (const NpcActor* cand : mobs)
    {
        if (Distance(cand->pos, c.world.pos) > maxRange)
            continue;
        int cnt = 0;
        double sx = 0, sy = 0, sz = 0;
        for (const NpcActor* o : mobs)
            if (Distance(o->pos, cand->pos) <= rad)
            {
                ++cnt;
                sx += o->pos.x;
                sy += o->pos.y;
                sz += o->pos.z;
            }
        if (cnt > bestCount)
        {
            bestCount = cnt;
            Position avg{float(sx / cnt), float(sy / cnt), float(sz / cnt)};
            bestCenter = Distance(avg, c.world.pos) <= maxRange ? avg : cand->pos;
        }
    }
    if (bestCount < minMobs)
        return std::nullopt;
    return bestCenter;
}

uint32 Assistant::NextSkill(const AssistantContext& context)
{
    const auto& ids = m_profile.attack.skillIds;
    if (ids.empty() || !SkillTimeOk(context.now))
        return 0;
    // Okçu 3'lü (515) + 5'li (555) dönüşümlü kombo
    if (m_profile.attack.combo35)
    {
        std::vector<uint32> combo;
        for (uint32 id : ids)
            if ((id % 1000 == 555 || id % 1000 == 515) && context.skillReady(id) && !SkillPaused(id, context.now))
                combo.push_back(id);
        if (!combo.empty())
        {
            for (uint32 id : combo)
                if (id != m_lastAtkSkillId)
                    return id;
            return combo.front();
        }
    }
    if (m_profile.attack.order == "round-robin")
    {
        for (size_t n = 0; n < ids.size(); ++n)
        {
            const uint32 id = ids[(m_roundRobin + n) % ids.size()];
            if (context.skillReady(id) && !SkillPaused(id, context.now))
                return id;
        }
        return 0;
    }
    if (m_profile.attack.order == "random")
    {
        std::vector<uint32> ready;
        for (uint32 id : ids)
            if (context.skillReady(id) && !SkillPaused(id, context.now))
                ready.push_back(id);
        return ready.empty() ? 0 : ready[size_t(context.now / 97) % ready.size()];
    }
    if (m_profile.attack.order == "longest-cooldown")
    {
        // Hazır olanlardan en uzun süredir bekleyen (en eski hazır olma anı)
        uint32 best = 0;
        int64_t oldest = INT64_MAX;
        for (uint32 id : ids)
            if (context.skillReady(id) && !SkillPaused(id, context.now))
            {
                const int64_t at = context.readyAt ? context.readyAt(id) : 0;
                if (at < oldest)
                {
                    oldest = at;
                    best = id;
                }
            }
        return best;
    }
    for (uint32 id : ids)
        if (context.skillReady(id) && !SkillPaused(id, context.now))
            return id;
    return 0;
}

AssistantIntent Assistant::Decide(const AssistantContext& c)
{
    AssistantIntent intent;
    auto set = [&](AssistantIntent::Kind kind, std::string reason) {
        intent.kind = kind;
        intent.reason = std::move(reason);
        m_status = intent.reason;
        return intent;
    };
    if (!m_running && !m_profile.enabled)
    {
        m_status = "kapalı";
        return intent;
    }
    const bool support = m_profile.enabled; // Aktif
    const bool bot = m_running;              // Bot başlatıldı (saldırı)

    // 1) Ölüm
    if (c.world.dead || (c.self.maxHp > 0 && c.self.hp <= 0))
    {
        if (!m_deadSince)
            m_deadSince = c.now;
        m_approachTarget = -1;
        if (m_profile.death.respawn && c.now - m_deadSince >= kRespawnDelayMs)
        {
            m_deadSince = c.now; // yanıt gelmezse 3 sn sonra yeniden
            m_returnAfterRespawn = m_profile.death.returnToFarm;
            m_deathChatPending = m_profile.death.chat;
            return set(AssistantIntent::Kind::Respawn, "yeniden doğuyor");
        }
        return set(AssistantIntent::Kind::None, "öldü");
    }
    m_deadSince = 0;

    // Genie: av sunucuda; Genie'yi karakter başlatır / şarj eder. İksir ve saldırı Genie'nindir.
    if (m_profile.useGenie && bot)
    {
        m_engaged = false;
        return set(AssistantIntent::Kind::None, "Genie avlıyor");
    }

    // 2) İksir şeridi (büyü sürerken de çalışır)
    const struct
    {
        const AssistantProfile::Potion& potion;
        int percent;
        int type;
        const char* label;
    } lanes[2] = {
        {m_profile.hp, Percent(c.self.hp, c.self.maxHp), 1, "HP iksiri"},
        {m_profile.mp, Percent(c.self.mp, c.self.maxMp), 2, "MP iksiri"},
    };
    for (int lane = 0; lane < 2 && support; ++lane)
    {
        const auto& l = lanes[lane];
        if (!l.potion.enabled || l.percent >= l.potion.threshold || c.now - m_potionAt[lane] < kPotionIntervalMs)
            continue;
        if (const uint32 item = PickPotion(c.self, l.type, l.potion.itemId, c))
        {
            m_potionAt[lane] = c.now;
            intent.itemId = item;
            return set(AssistantIntent::Kind::UseItem, l.label);
        }
    }

    const int hpPercent = Percent(c.self.hp, c.self.maxHp);
    // Rogue Minor
    if (support && m_profile.minor.enabled && hpPercent < m_profile.minor.threshold && c.now - m_minorAt >= m_profile.minor.intervalMs && !c.casting)
    {
        const uint32 minor = uint32(c.self.classId) * 1000 + 705;
        if (GameData::Get(c.world.isKo1298).FindSkill(minor) && c.skillReady(minor))
        {
            m_minorAt = c.now;
            intent.skillId = minor;
            intent.targetId = int32(c.world.selfId);
            return set(AssistantIntent::Kind::CastSkill, "Minor");
        }
    }
    // Dinlenme: o türden iksir yoksa otur, HP ve MP standAbove'a gelince kalk
    const int mpPercent = Percent(c.self.mp, c.self.maxMp);
    if (!c.sitting && m_sitReason.size())
        m_sitReason.clear(); // sunucu / kullanıcı kaldırdı
    if (c.sitting && m_sitReason == "rest")
    {
        const bool full = hpPercent >= m_profile.rest.standAbove && (!m_profile.rest.mp || mpPercent >= m_profile.rest.standAbove);
        if (full || !c.pausedFor.empty())
        {
            m_sitReason.clear();
            return set(AssistantIntent::Kind::Stand, "kalkıyor");
        }
        return set(AssistantIntent::Kind::None, "dinleniyor");
    }
    if (support && !c.sitting && !c.moving && !c.casting && c.pausedFor.empty())
    {
        const bool hpRest = m_profile.rest.enabled && hpPercent < m_profile.rest.hpBelow && !PickPotion(c.self, 1, m_profile.hp.itemId, c);
        const bool mpRest = m_profile.rest.mp && mpPercent < m_profile.rest.mpBelow && !PickPotion(c.self, 2, m_profile.mp.itemId, c);
        if (hpRest || mpRest)
        {
            m_sitReason = "rest";
            return set(AssistantIntent::Kind::Sit, hpRest ? "HP için dinleniyor" : "MP için dinleniyor");
        }
    }
    if (!c.pausedFor.empty())
        return set(AssistantIntent::Kind::None, c.pausedFor);
    // Boştayken oturma: yapılacak iş çıkınca kalkılır (asistanın oturttuğu durumda)
    if (c.sitting && m_sitReason == "idle")
    {
        AssistantIntent next = Probe(c);
        if (next.kind == AssistantIntent::Kind::Chat)
            return next;
        if (next.kind == AssistantIntent::Kind::None)
            return set(AssistantIntent::Kind::None, m_status == "bekliyor" || m_status == "hedef bekliyor" ? "boşta oturuyor" : m_status);
        m_sitReason.clear();
        m_idleSince = 0;
        return set(AssistantIntent::Kind::Stand, "kalkıyor: " + next.reason);
    }
    // Oturan karakterde önce deneme (iş varsa kalkılır, iş bir sonraki tick'te yapılır)
    AssistantIntent active = c.sitting ? Probe(c) : DecideActive(c);
    const bool idle = active.kind == AssistantIntent::Kind::None && !c.moving && !c.casting
        && (active.reason == "bekliyor" || active.reason == "hedef bekliyor");
    if (!idle)
    {
        m_idleSince = 0;
        // Kullanıcının oturttuğu karakter iş çıkınca kalkar
        if (c.sitting && active.kind != AssistantIntent::Kind::None && active.kind != AssistantIntent::Kind::Chat)
            return set(AssistantIntent::Kind::Stand, "kalkıyor: " + active.reason);
        return active;
    }
    if (support && m_profile.rest.idle && !c.sitting)
    {
        if (!m_idleSince)
            m_idleSince = c.now;
        if (c.now - m_idleSince >= int64_t(m_profile.rest.idleSeconds) * 1000)
        {
            m_sitReason = "idle";
            return set(AssistantIntent::Kind::Sit, "boşta oturuyor");
        }
    }
    return active;
}

AssistantIntent Assistant::Probe(const AssistantContext& c)
{
    const auto partyBuffUntil = m_partyBuffUntil;
    const auto partyHealLock = m_partyHealLock;
    const auto partyCureLock = m_partyCureLock;
    const auto mobDebuffUntil = m_mobDebuffUntil;
    const auto selfSkillAt = m_selfSkillAt;
    const int64_t lastSkillAt = m_lastSkillAt, lastBasicAt = m_lastBasicAt, chatWait = m_deathChatWaitUntil;
    const size_t roundRobin = m_roundRobin;
    const int32 approachTarget = m_approachTarget;
    const Position approachPos = m_approachPos;
    const bool chatPending = m_deathChatPending;
    const double spreadAngle = m_spreadAngle;
    const float spreadRadius = m_spreadRadius;
    const int64_t spreadNextAt = m_spreadNextAt;
    const bool spreadInit = m_spreadInit;
    AssistantIntent intent = DecideActive(c);
    m_partyBuffUntil = partyBuffUntil;
    m_partyHealLock = partyHealLock;
    m_partyCureLock = partyCureLock;
    m_mobDebuffUntil = mobDebuffUntil;
    m_selfSkillAt = selfSkillAt;
    m_lastSkillAt = lastSkillAt;
    m_lastBasicAt = lastBasicAt;
    m_deathChatWaitUntil = chatWait;
    m_roundRobin = roundRobin;
    m_approachTarget = approachTarget;
    m_approachPos = approachPos;
    m_spreadAngle = spreadAngle;
    m_spreadRadius = spreadRadius;
    m_spreadNextAt = spreadNextAt;
    m_spreadInit = spreadInit;
    // Sohbet oturarak da yazılır: deneme sırasında üretildiyse geçerli kalır
    if (intent.kind != AssistantIntent::Kind::Chat)
        m_deathChatPending = chatPending;
    return intent;
}

AssistantIntent Assistant::DecideActive(const AssistantContext& c)
{
    AssistantIntent intent;
    auto set = [&](AssistantIntent::Kind kind, std::string reason) {
        intent.kind = kind;
        intent.reason = std::move(reason);
        m_status = intent.reason;
        return intent;
    };
    const int hpPercent = Percent(c.self.hp, c.self.maxHp);
    const int mpPercent = Percent(c.self.mp, c.self.maxMp);
    if (c.casting)
        return set(AssistantIntent::Kind::None, "büyü yapıyor");
    const bool support = m_profile.enabled, bot = m_running;

    // 2b) Ölümden sonra: blink geçince partiye mesaj, 2 sn sonra farma dönüş (eski deathReturnChat)
    if (m_deathChatPending && !c.world.blinking)
    {
        m_deathChatPending = false;
        m_deathChatWaitUntil = c.now + 2000;
        intent.text = m_profile.death.chatText;
        return set(AssistantIntent::Kind::Chat, "partiye yazıyor");
    }
    if (m_deathChatPending || c.now < m_deathChatWaitUntil)
        return set(AssistantIntent::Kind::None, "dirildi, bekliyor");

    // 3) Kendine skill'ler: buff yuvası boşsa / HP-MP eşiğin altındaysa / aralık dolunca
    for (const auto& buff : m_profile.buffs)
    {
        if (!buff.enabled || !support)
            continue;
        const SkillRow* skill = GameData::Get(c.world.isKo1298).FindSkill(buff.skillId);
        if (!skill || !c.skillReady(buff.skillId))
            continue;
        if ((skill->cureType == 1 || skill->cureType == 2) && !CureNeeded(skill->cureType, c.selfEffects))
            continue;
        if (buff.mode == "buff" && skill->buffType > 0 && c.world.buffs.contains(uint8(skill->buffType)))
            continue;
        if (buff.mode == "hp" && hpPercent >= buff.threshold)
            continue;
        if (buff.mode == "mp" && mpPercent >= buff.threshold)
            continue;
        if (buff.mode == "interval")
        {
            const auto it = m_selfSkillAt.find(buff.skillId);
            if (it != m_selfSkillAt.end() && c.now - it->second < int64_t(buff.intervalSeconds) * 1000)
                continue;
        }
        if (c.moving && skill->castTime > 0)
            return set(AssistantIntent::Kind::StopMoving, "skill için duruyor");
        m_selfSkillAt[buff.skillId] = c.now;
        intent.skillId = buff.skillId;
        intent.targetId = int32(c.world.selfId);
        return set(AssistantIntent::Kind::CastSkill, (buff.mode == "buff" ? "buff: " : "kendine: ") + skill->name);
    }

    // 3b) Parti iyileştirme, cure ve buff'lar
    bool partyNeedsHealNow = false;
    if (support && m_profile.party.heal && c.bestHealSkill)
    {
        auto threshold = [&](const std::string& name) {
            for (const auto& row : m_profile.party.healMembers)
                if (row.name == name)
                    return row.threshold;
            return m_profile.party.healThreshold;
        };
        int needyCount = 0;
        bool groupAwaited = false;
        const AssistantContext::Member* weakest = nullptr;
        int weakestPct = 100;
        for (const auto& m : c.party)
        {
            if (m.maxHp <= 0 || m.hp <= 0)
                continue;
            if (m.id != c.world.selfId && (!m.visible || Distance(m.pos, c.world.pos) > 30.f))
                continue;
            const int pct = Percent(m.hp, m.maxHp);
            const int thr = threshold(m.name);
            if (pct >= thr)
                continue;
            partyNeedsHealNow = true;
            const auto lockIt = m_partyHealLock.find(m.id);
            const bool locked = lockIt != m_partyHealLock.end() && c.now < lockIt->second;
            ++needyCount;
            if (locked)
            {
                groupAwaited = true;
                continue;
            }
            if (!weakest || pct < weakestPct)
            {
                weakest = &m;
                weakestPct = pct;
            }
        }
        // A) Grup Heal (2+ üye eşik altında ve kilit beklemiyorsa)
        if (m_profile.party.groupHeal && needyCount >= 2 && !groupAwaited && c.groupHealSkill)
        {
            if (const uint32 grp = c.groupHealSkill(m_profile.party.groupHealSkill); grp && c.skillReady(grp))
            {
                for (const auto& m : c.party)
                    m_partyHealLock[m.id] = c.now + 800;
                intent.skillId = grp;
                intent.targetId = -1;
                intent.position = c.world.pos;
                intent.aim = true;
                return set(AssistantIntent::Kind::CastSkill, "grup iyileştirme");
            }
        }
        // B) Tekli Heal: <%35 acil Complete Heal -> seçili tavan skill -> MP kademe düşüşü (ladder)
        if (weakest)
        {
            uint32 heal = 0;
            if (m_profile.party.emergencyHeal && weakestPct < 35 && c.completeHealSkill)
                heal = c.completeHealSkill();
            if (!heal)
            {
                if (m_profile.party.healSkill && c.skillReady(m_profile.party.healSkill))
                    heal = m_profile.party.healSkill;
                else if (c.healLadderSkill)
                    heal = c.healLadderSkill(m_profile.party.healSkill);
                else
                    heal = c.bestHealSkill();
            }
            if (heal && c.skillReady(heal))
            {
                m_partyHealLock[weakest->id] = c.now + 800;
                intent.skillId = heal;
                intent.targetId = int32(weakest->id);
                return set(AssistantIntent::Kind::CastSkill, "parti iyileştirme: " + weakest->name);
            }
        }
    }
    if (support && m_profile.party.cure && c.cureSkill)
    {
        // Kendisi (partide değilse de) ve 30m içindeki görünen canlı üyeler
        struct SickUnit { uint32 id; float dist; uint8 effects; };
        std::vector<SickUnit> sick;
        auto pushSick = [&](uint32 id, float dist, uint8 eff) {
            if (!eff)
                return;
            const auto lockIt = m_partyCureLock.find(id);
            if (lockIt != m_partyCureLock.end() && c.now < lockIt->second)
                return;
            sick.push_back({id, dist, eff});
        };
        pushSick(c.world.selfId, 0.f, c.selfEffects);
        for (const auto& m : c.party)
            if (m.id != c.world.selfId && m.visible && m.effects && m.hp > 0)
            {
                const float d = Distance(m.pos, c.world.pos);
                if (d <= 30.f)
                    pushSick(m.id, d, m.effects);
            }
        if (!sick.empty())
        {
            int in25m = 0;
            for (const auto& s : sick)
                if (s.dist <= 25.f)
                    ++in25m;
            // A) Parti Cure (Bless of God 671): 25m içinde 2+ debuff'lı üye
            if (m_profile.party.partyCure && in25m >= 2 && c.partyCureSkill)
            {
                if (const uint32 pc = c.partyCureSkill(); pc && c.skillReady(pc))
                {
                    m_partyCureLock[c.world.selfId] = c.now + 3500;
                    for (const auto& m : c.party)
                        m_partyCureLock[m.id] = c.now + 3500;
                    intent.skillId = pc;
                    intent.targetId = -1;
                    intent.position = c.world.pos;
                    intent.aim = true;
                    return set(AssistantIntent::Kind::CastSkill, "parti cure");
                }
            }
            // B) Tekli Cure
            for (const auto& s : sick)
                if (const uint32 cure = c.cureSkill(s.effects))
                {
                    m_partyCureLock[s.id] = c.now + 3500;
                    intent.skillId = cure;
                    intent.targetId = int32(s.id);
                    return set(AssistantIntent::Kind::CastSkill, s.id == c.world.selfId ? "cure: kendine" : "cure: parti");
                }
        }
    }
    for (uint32 buffSkill : m_profile.party.buffs)
    {
        const SkillRow* skill = GameData::Get(c.world.isKo1298).FindSkill(buffSkill);
        if (!support || !skill || !c.skillReady(buffSkill))
            continue;
        if (skill->cureType == 1 || skill->cureType == 2)
        {
            for (const auto& m : c.party)
                if ((m.id == c.world.selfId || (m.visible && Distance(m.pos, c.world.pos) <= 30.f))
                    && CureNeeded(skill->cureType, m.id == c.world.selfId ? c.selfEffects : m.effects))
                {
                    const auto lockIt = m_partyCureLock.find(m.id);
                    if (lockIt != m_partyCureLock.end() && c.now < lockIt->second)
                        continue;
                    m_partyCureLock[m.id] = c.now + 3500;
                    intent.skillId = buffSkill;
                    intent.targetId = int32(m.id);
                    return set(AssistantIntent::Kind::CastSkill, "cure: " + m.name);
                }
            continue;
        }
        const int64_t refresh = 1000ll * (m_profile.party.buffRefreshSeconds ? m_profile.party.buffRefreshSeconds
            : skill->buffDuration > 0 ? skill->buffDuration : 60);
        for (const auto& m : c.party)
        {
            if (m.hp <= 0)
                continue;
            if (m.id != c.world.selfId && (!m.visible || Distance(m.pos, c.world.pos) > 30.f))
                continue;
            auto& until = m_partyBuffUntil[{buffSkill, m.id}];
            if (until && c.now < until)
                continue;
            // Sunucu 0x31 onayı gelene kadar geçici 4.5 sn bekleme (onay gelince gerçek süre yazılır; gelmezse refresh)
            until = c.now + (c.world.isKo1298 ? 4500ll : refresh);
            intent.skillId = buffSkill;
            intent.targetId = int32(m.id);
            return set(AssistantIntent::Kind::CastSkill, "parti buff: " + m.name);
        }
    }
    // 3c) Lideri takip (lider kendisi değilse) — Dağınık Takip (followSpread) destekli
    const AssistantContext::Member* leader = nullptr;
    for (const auto& m : c.party)
        if (m.leader && m.id != c.world.selfId)
            leader = &m;
    if (support && !c.manualMoving && !c.leaderOnTrip && m_profile.party.follow && leader && leader->visible)
    {
        const float d = Distance(leader->pos, c.world.pos);
        const bool fighting = c.world.target.id >= 0 && c.world.target.hpKnown && c.world.target.hp > 0;
        if (m_profile.party.followSpread && d <= 18.f)
        {
            // Her karakter selfId % 7 baz açısı + hafif kayma ile liderin etrafında doğal konumlanır
            if (!m_spreadInit || c.now >= m_spreadNextAt)
            {
                const int slot = int(c.world.selfId % 7);
                const double baseAngle = slot * (6.283185307179586 / 7.0);
                const uint32 mix = uint32((c.now / 1000) * 2654435761u ^ (c.world.selfId * 2246822519u));
                const double jitter = (double(mix % 1000) / 1000.0 - 0.5) * 1.1; // ~±31 derece
                m_spreadAngle = baseAngle + jitter;
                const float maxRad = std::clamp(m_profile.party.followDistance, 2.4f, 5.0f);
                m_spreadRadius = 2.2f + float((mix >> 10) % 1000) / 1000.f * std::max(0.4f, maxRad - 2.2f);
                m_spreadNextAt = c.now + 8000 + int64_t((mix >> 20) % 6000);
                m_spreadInit = true;
            }
            const Position spot{
                leader->pos.x + float(std::cos(m_spreadAngle)) * m_spreadRadius,
                leader->pos.y,
                leader->pos.z + float(std::sin(m_spreadAngle)) * m_spreadRadius
            };
            const float distSpot = Distance(spot, c.world.pos);
            if ((distSpot > 2.4f || d > m_profile.party.followDistance + 2.5f) && (!fighting || d > 15.f))
            {
                if (!c.moving || Distance(m_approachPos, spot) > kReapproach)
                {
                    m_approachPos = spot;
                    intent.position = spot;
                    return set(AssistantIntent::Kind::MoveTo, "lideri takip ediyor (dağınık)");
                }
                return set(AssistantIntent::Kind::None, "lideri takip ediyor (dağınık)");
            }
        }
        else if (d > m_profile.party.followDistance + 2 && (!fighting || d > 18))
        {
            if (!c.moving || Distance(m_approachPos, leader->pos) > kReapproach)
            {
                m_approachPos = leader->pos;
                intent.position = leader->pos;
                return set(AssistantIntent::Kind::MoveTo, "lideri takip ediyor");
            }
            return set(AssistantIntent::Kind::None, "lideri takip ediyor");
        }
    }

    // 4) Ölümden sonra farm alanına dönüş (bot)
    if (!bot)
    {
        m_returnAfterRespawn = false;
        m_engaged = false;
        return set(AssistantIntent::Kind::None, "bekliyor");
    }
    if (m_returnAfterRespawn)
    {
        if (Distance(c.world.pos, m_center) <= kCenterSlack)
            m_returnAfterRespawn = false;
        else
        {
            if (!c.moving)
            {
                intent.position = m_center;
                return set(AssistantIntent::Kind::MoveTo, "farm alanına dönüyor");
            }
            return set(AssistantIntent::Kind::None, "farm alanına dönüyor");
        }
    }

    m_engaged = false;
    if (!m_profile.attack.enabled)
        return set(AssistantIntent::Kind::None, "bekliyor");

    // 4b) Doğuş AoE'si: ölçülen doğuş anından büyü süresi kadar önce, doğuş noktalarının ortasına
    if (m_profile.attack.spawnAoe)
    {
        ObserveSpawns(c);
        const SkillRow* ground = nullptr;
        for (uint32 id : m_profile.attack.skillIds)
            if (const SkillRow* s = GameData::Get(c.world.isKo1298).FindSkill(id); s && ClassifySkillTarget(s->target) == SkillTargetRule::GroundArea && c.skillReady(id))
            {
                ground = s;
                break;
            }
        if (ground && SkillTimeOk(c.now))
        {
            const int64_t lead = int64_t(ground->castTime) * 100 + 300;
            for (auto& [id, row] : m_spawns)
            {
                if (row.alive || row.reserved || row.attempts >= 2 || row.respawns.size() < 2 || !row.deathAt)
                    continue;
                double mean = 0, var = 0;
                for (int64_t v : row.respawns)
                    mean += double(v);
                mean /= double(row.respawns.size());
                for (int64_t v : row.respawns)
                    var += (double(v) - mean) * (double(v) - mean);
                if (std::sqrt(var / double(row.respawns.size())) > 350)
                    continue; // düzensiz doğuş
                const int64_t due = row.deathAt + int64_t(mean);
                if (c.now < due - lead - 50 || c.now > due - lead + 250)
                    continue;
                Position at = row.pos;
                if (!row.births.empty())
                {
                    at = {0, row.pos.y, 0};
                    for (const auto& b : row.births)
                        at.x += b.x / float(row.births.size()), at.z += b.z / float(row.births.size());
                }
                if (!InFarmArea(at) || Distance(at, c.world.pos) > float(std::max(1, ground->validDistance)))
                    continue;
                row.reserved = true;
                ++row.attempts;
                m_lastSkillAt = c.now;
                intent.skillId = ground->id;
                intent.position = at;
                intent.aim = true;
                return set(AssistantIntent::Kind::CastSkill, "doğuş AoE: " + ground->name);
            }
        }
    }
    // 4c) Sabit noktaya yer AoE'si (noktanın 8 m yakınında saldırılabilir yaratık varsa)
    for (const auto& point : m_profile.attack.points)
    {
        const SkillRow* skill = GameData::Get(c.world.isKo1298).FindSkill(point.skillId);
        if (!skill || !c.skillReady(point.skillId) || !SkillTimeOk(c.now))
            continue;
        const Position at{point.x, c.world.pos.y, point.z};
        if (Distance(at, c.world.pos) > float(std::max(1, skill->validDistance)))
            continue;
        const bool busy = std::any_of(c.world.npcs.begin(), c.world.npcs.end(), [&](const auto& e) {
            return Allowed(e.second) && !e.second.dead && Distance(e.second.pos, at) <= 8.f;
        });
        if (!busy)
            continue;
        m_lastSkillAt = c.now;
        intent.skillId = point.skillId;
        intent.position = at;
        intent.aim = true;
        return set(AssistantIntent::Kind::CastSkill, "sabit nokta: " + skill->name);
    }

    // 4d) Dinamik Küme AoE'si (aoeMode == "cluster"): hedef seçili olmasa bile en yoğun mob kümesinin ortasına alan büyüsü
    if (m_profile.attack.aoeMode == "cluster" && SkillTimeOk(c.now))
    {
        for (uint32 id : m_profile.attack.skillIds)
        {
            const SkillRow* sk = GameData::Get(c.world.isKo1298).FindSkill(id);
            if (!sk || ClassifySkillTarget(sk->target) != SkillTargetRule::GroundArea || !c.skillReady(id) || SkillPaused(id, c.now))
                continue;
            if (partyNeedsHealNow && sk->castTime > 0)
                continue;
            if (auto pt = ComputeClusterAoe(*sk, c))
            {
                if (c.moving && sk->castTime > 0)
                    return set(AssistantIntent::Kind::StopMoving, "küme AoE için duruyor");
                m_lastSkillAt = c.now;
                m_lastAtkSkillId = id;
                intent.skillId = id;
                intent.position = *pt;
                intent.aim = true;
                return set(AssistantIntent::Kind::CastSkill, "küme AoE: " + sk->name);
            }
        }
    }

    // 5) Hedef (NPC veya PvP bölgesinde karşı ırk oyuncu)
    const TargetInfo& target = c.world.target;
    const bool pvpOn = PvpZoneActive(c);
    const NpcActor* npc = nullptr;
    const UserActor* enemyUser = nullptr;
    if (target.id >= 0)
    {
        if (auto it = c.world.npcs.find(uint32(target.id)); it != c.world.npcs.end())
            npc = &it->second;
        else if (pvpOn)
            if (auto uit = c.world.users.find(uint32(target.id)); uit != c.world.users.end())
                enemyUser = &uit->second;
    }
    const bool npcValid = npc && Allowed(*npc) && !npc->dead && !(target.hpKnown && target.hp <= 0)
        && InHuntArea(*npc, c, 10, false) && !Ignored(npc->id, c.now)
        && !(pvpOn && m_profile.attack.pvpPriority == "pvp_only");
    const bool userValid = enemyUser && IsHostileUser(*enemyUser, c, 10) && !(target.hpKnown && target.hp <= 0);
    const bool targetValid = npcValid || userValid;

    // Lider modu: liderin hedefi (aynı Manager'daki lider karakterden) seçilir
    const bool leaderMode = m_profile.attack.selectionMode == "leader" || m_profile.party.assist;
    if (leaderMode && c.leaderTarget > 0 && c.leaderTarget != target.id
        && (c.world.npcs.contains(uint32(c.leaderTarget)) || (pvpOn && c.world.users.contains(uint32(c.leaderTarget)))))
    {
        intent.targetId = c.leaderTarget;
        return set(AssistantIntent::Kind::SelectTarget, "liderin hedefi");
    }
    // PvP önceliği (pvp_first): mob keserken menzile karşı ırk girerse anında hedefi ona çevir
    if (pvpOn && m_profile.attack.pvpPriority == "pvp_first" && m_profile.attack.selectionMode == "automatic" && !leaderMode && !userValid)
    {
        if (const int32 pvpNext = PickEnemyPlayer(c); pvpNext >= 0 && pvpNext != target.id)
        {
            intent.targetId = pvpNext;
            return set(AssistantIntent::Kind::SelectTarget, "PvP hedefi seçiliyor");
        }
    }
    if (!targetValid)
    {
        m_approachTarget = -1;
        if (m_profile.attack.selectionMode == "manual")
            return set(AssistantIntent::Kind::None, "el ile hedef bekleniyor");
        if (leaderMode)
            return set(AssistantIntent::Kind::None, "liderin hedefi bekleniyor");
        const int32 next = PickTarget(c);
        if (next >= 0)
        {
            intent.targetId = next;
            return set(AssistantIntent::Kind::SelectTarget, "hedef seçiyor");
        }
        if (m_profile.attack.returnToCenter && Distance(c.world.pos, m_center) > kCenterSlack)
        {
            if (!c.moving)
            {
                intent.position = m_center;
                return set(AssistantIntent::Kind::MoveTo, "merkeze dönüyor");
            }
            return set(AssistantIntent::Kind::None, "merkeze dönüyor");
        }
        return set(AssistantIntent::Kind::None, "hedef bekliyor");
    }
    const uint32 targetUid = npcValid ? npc->id : enemyUser->id;
    const Position& targetPos = npcValid ? npc->pos : enemyUser->pos;
    m_engaged = true;
    if (target.hpKnown || m_hpWaitTarget != target.id)
    {
        m_hpWaitTarget = target.hpKnown ? -1 : target.id;
        m_hpWaitSince = c.now;
        m_hpRetries = 0;
    }
    else if (c.now - m_hpWaitSince >= kHpWaitMs)
    {
        m_hpWaitSince = c.now;
        if (++m_hpRetries > kHpRetries)
        {
            m_ignored[targetUid] = c.now + kIgnoreMs;
            m_hpWaitTarget = -1;
            return set(AssistantIntent::Kind::None, "hedef yanıt vermiyor, bırakıldı");
        }
        intent.targetId = target.id;
        intent.force = true;
        return set(AssistantIntent::Kind::SelectTarget, "hedef yeniden seçiliyor");
    }

    // 5b) Priest DB (Debuff) rotasyonu: hedefe yürümeden önce 30m menzilli debuff'lar atılır
    const float distance = Distance(targetPos, c.world.pos);
    if (!m_profile.attack.debuffSkillIds.empty() && SkillTimeOk(c.now))
    {
        const auto mobIt = m_mobDebuffUntil.find(targetUid);
        for (uint32 dbId : m_profile.attack.debuffSkillIds)
        {
            if (mobIt != m_mobDebuffUntil.end())
            {
                const auto skIt = mobIt->second.find(dbId);
                if (skIt != mobIt->second.end() && skIt->second > c.now)
                    continue;
            }
            const SkillRow* dbSkill = GameData::Get(c.world.isKo1298).FindSkill(dbId);
            if (!dbSkill || !c.skillReady(dbId) || SkillPaused(dbId, c.now))
                continue;
            if (partyNeedsHealNow && dbSkill->castTime > 0)
                continue; // partide acil heal varken cast süreli debuff atma
            const float dbRange = dbSkill->validDistance > 0 ? float(dbSkill->validDistance) : 30.f;
            if (distance > dbRange)
                continue;
            if (c.moving && dbSkill->castTime > 0)
                return set(AssistantIntent::Kind::StopMoving, "debuff için duruyor");
            m_mobDebuffUntil[targetUid][dbId] = c.now + 4000; // 0x31 onayı gelene kadar geçici kilit
            m_lastSkillAt = c.now;
            intent.skillId = dbId;
            if (ClassifySkillTarget(dbSkill->target) == SkillTargetRule::GroundArea)
            {
                intent.targetId = -1;
                intent.position = targetPos;
                intent.aim = true;
            }
            else
            {
                intent.targetId = target.id;
            }
            return set(AssistantIntent::Kind::CastSkill, "debuff: " + dbSkill->name);
        }
    }

    // 6) Menzil ve yaklaşma
    const uint32 skillId = NextSkill(c);
    const SkillRow* skill = skillId ? GameData::Get(c.world.isKo1298).FindSkill(skillId) : nullptr;
    float range = c.attackRange;
    if (m_profile.attack.combo35)
        range = 2.0f; // 3'lü/5'li okların tamamının hedefe girmesi için yakın mesafe
    else if (skill && skill->validDistance > 0)
        range = std::max(range, float(skill->validDistance));
    else if (!skill && !m_profile.attack.basicAttack)
        range = std::max(range, AttackReach(c));
    if (distance > range)
    {
        if (!m_profile.attack.approach)
            return set(AssistantIntent::Kind::None, "hedef menzil dışında");
        // Hedefin dibine değil, menzilin 1 m içine yürünür (daha erken saldırı, daha az yeniden rota)
        const float stopAt = std::max(0.5f, range - 1.f);
        const float pull = distance > 0 ? std::min(1.f, stopAt / distance) : 0.f;
        Position goal{targetPos.x + (c.world.pos.x - targetPos.x) * pull, targetPos.y, targetPos.z + (c.world.pos.z - targetPos.z) * pull};
        if (npcValid && m_profile.attack.reposition && InFarmArea(c.world.pos))
        {
            // Farm alanındaki yaratıkların ortası hedefe menzil içindeyse oraya, değilse hedefe menzil kadar yaklaş
            double mx = 0, mz = 0;
            int n = 0;
            for (const auto& [id, other] : c.world.npcs)
                if (Allowed(other) && !other.dead && InFarmArea(other.pos))
                    mx += other.pos.x, mz += other.pos.z, ++n;
            const float stop = std::max(0.5f, range - 0.5f);
            Position mean{float(n ? mx / n : targetPos.x), targetPos.y, float(n ? mz / n : targetPos.z)};
            if (Distance(mean, targetPos) <= stop && InFarmArea(mean))
                goal = mean;
            else
            {
                const float scale = distance > 0 ? std::min(1.f, stop / distance) : 0.f;
                goal = {targetPos.x + (c.world.pos.x - targetPos.x) * scale, targetPos.y, targetPos.z + (c.world.pos.z - targetPos.z) * scale};
            }
        }
        const float reapproach = std::max(kReapproach, distance * 0.25f);
        if (!c.moving || m_approachTarget != target.id || Distance(m_approachPos, targetPos) > reapproach)
        {
            // Önceki yürüyüş bittiği halde mesafe azalmadıysa (rota hedefe varamıyor) sayılır
            if (m_approachTarget == target.id && !c.moving)
            {
                m_approachStuck = distance > m_approachLastDist - 0.5f ? m_approachStuck + 1 : 0;
                if (m_approachStuck >= kApproachStuck)
                {
                    m_ignored[targetUid] = c.now + kIgnoreMs;
                    m_approachTarget = -1;
                    m_approachStuck = 0;
                    return set(AssistantIntent::Kind::None, "hedefe ulaşılamıyor, bırakıldı");
                }
            }
            else if (m_approachTarget != target.id)
                m_approachStuck = 0;
            m_approachLastDist = distance;
            m_approachTarget = target.id;
            m_approachPos = targetPos;
            intent.position = goal;
            intent.targetId = target.id;
            return set(AssistantIntent::Kind::MoveTo, (npcValid && m_profile.attack.reposition) ? "yaratık grubuna yaklaşıyor" : "hedefe yaklaşıyor");
        }
        return set(AssistantIntent::Kind::None, "hedefe yaklaşıyor");
    }
    if (c.moving && c.now < m_kiteStopAt)
        return set(AssistantIntent::Kind::None, "kite");
    if (c.moving)
        return set(AssistantIntent::Kind::StopMoving, "menzilde, duruyor");
    m_approachTarget = -1;
    m_approachStuck = 0;
    if (!skill && m_profile.attack.kite && !m_profile.attack.ksMode && c.now >= m_kiteAt && InFarmArea(c.world.pos) && InFarmArea(targetPos))
    {
        const float reach = AttackReach(c);
        if (reach > 1.f)
        {
            // Hedeften uzaklaşan, menzil içinde kalan, farm alanındaki en iyi nokta (en fazla 4 m adım)
            const float stop = std::max(0.5f, reach - 0.5f);
            const double base = std::atan2(double(c.world.pos.z) - targetPos.z, double(c.world.pos.x) - targetPos.x);
            static const double turns[] = {0, 0.35, -0.35, 0.7, -0.7, 1.05, -1.05, 1.57, -1.57, 2.36, -2.36, 3.14};
            Position best = c.world.pos;
            float bestAway = -1;
            for (double t : turns)
            {
                const double angle = base + t;
                const float px = float(targetPos.x + std::cos(angle) * stop), pz = float(targetPos.z + std::sin(angle) * stop);
                const float travel = float(std::hypot(px - c.world.pos.x, pz - c.world.pos.z));
                if (travel < 0.5f)
                    continue;
                const float step = std::min(4.f, travel) / travel;
                const Position next{c.world.pos.x + (px - c.world.pos.x) * step, c.world.pos.y, c.world.pos.z + (pz - c.world.pos.z) * step};
                const float away = Distance(next, targetPos);
                if (!InFarmArea(next) || away > reach || away < distance + 0.2f)
                    continue;
                if (away > bestAway)
                {
                    bestAway = away;
                    best = next;
                }
            }
            if (bestAway >= 0)
            {
                m_kiteAt = c.now + 1000;
                m_kiteStopAt = c.now + 700;
                intent.position = best;
                return set(AssistantIntent::Kind::MoveTo, "kite");
            }
        }
    }

    // 7) Skill / normal vuruş
    if (skill && !(partyNeedsHealNow && skill->castTime > 0))
    {
        m_lastSkillAt = c.now;
        m_lastAtkSkillId = skillId;
        if (m_profile.attack.order == "round-robin")
            ++m_roundRobin;
        intent.skillId = skillId;
        intent.targetId = target.id;
        return set(AssistantIntent::Kind::CastSkill, "skill: " + skill->name);
    }
    if (m_profile.attack.basicAttack && c.basicReady && distance <= c.attackRange
        && (!m_profile.attack.basicIntervalMs || c.now - m_lastBasicAt >= m_profile.attack.basicIntervalMs))
    {
        m_lastBasicAt = c.now;
        intent.targetId = target.id;
        return set(AssistantIntent::Kind::BasicAttack, "normal vuruş");
    }
    return set(AssistantIntent::Kind::None, "saldırıyor");
}

void Assistant::OnIntentResult(const AssistantIntent& intent, bool ok, int64_t now)
{
    if (ok)
        return;
    // Başarısız skill kısa süre denenmez (bekleme süresi / MP / menzil gibi geçici nedenler); diğer skill ve vuruş sürer
    if (intent.kind == AssistantIntent::Kind::CastSkill && intent.skillId)
        m_skillPause[intent.skillId] = now + kSkillPauseMs;
    if (intent.targetId < 0 || uint32(intent.targetId) == 0)
        return;
    const uint32 id = uint32(intent.targetId);
    // Rota bulunamadı / hedef seçilemedi: hedef bir süre atlanır (eski quarantineTarget)
    if (intent.kind == AssistantIntent::Kind::MoveTo || intent.kind == AssistantIntent::Kind::SelectTarget)
    {
        m_ignored[id] = now + kIgnoreMs;
        return;
    }
    if (intent.kind != AssistantIntent::Kind::CastSkill && intent.kind != AssistantIntent::Kind::BasicAttack)
        return;
    // Skill / vuruş hatası canlı hedefi hemen bıraktırmaz: aynı hedefte kısa sürede art arda kFailLimit hata olursa bırakılır
    if (m_failTarget != intent.targetId || now - m_failSince > kFailWindowMs)
    {
        m_failTarget = intent.targetId;
        m_failCount = 0;
        m_failSince = now;
    }
    if (++m_failCount >= kFailLimit)
    {
        m_ignored[id] = now + kIgnoreMs;
        m_failTarget = -1;
        m_failCount = 0;
    }
}

void Assistant::OnTargetLost(uint32 targetId, int64_t)
{
    if (m_approachTarget >= 0 && uint32(m_approachTarget) == targetId)
        m_approachTarget = -1;
}

nlohmann::json Assistant::ToJson() const
{
    return {{"running", m_running}, {"active", m_profile.enabled}, {"status", m_status}, {"center", {m_center.x, m_center.z}},
        {"profile", m_profile.ToJson()}};
}
