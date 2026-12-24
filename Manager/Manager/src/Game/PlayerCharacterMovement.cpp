// ============================================================================
//  Navigasyon ve yürüyüş: harita bake'i iş havuzunda yüklenir, rota iş havuzunda hesaplanır,
//  yürüyüş oyun tick'inde (strand) ilerler ve WIZ_MOVE istemci ritmiyle gönderilir.
//  Bake'i olmayan haritada hedefe düz çizgide yürünür (Web'de "straight" görünür).
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"

#include <cmath>
#include <format>

namespace
{
constexpr float kRunSpeed = 4.5f;   // istemcinin koşu hızı (m/sn)
constexpr float kRouteSnap = 3.0f;  // rota uçlarının en yakın düğüme en fazla uzaklığı
constexpr double kMaxStep = 1.0;    // tick gecikse bile tek adımda en fazla 1 sn ilerlenir

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

nlohmann::json Vec(const Position& p)
{
    auto r = [](float v) { return std::round(v * 10.f) / 10.f; };
    // y bilinmiyorsa (rota en yakın katı seçer) null
    return nlohmann::json::array({r(p.x), p.y < 1e29f ? nlohmann::json(r(p.y)) : nlohmann::json(nullptr), r(p.z)});
}
} // namespace

void PlayerCharacter::EnsureNavigation()
{
    const uint16 zone = m_world.zone;
    const uint32 key = NavigationService::BakeKey(zone, m_world.zoneInstance);
    const std::string profile = m_world.isKo1298 ? "ko_1298" : "";
    if (zone == m_nav.zone && key == m_nav.key && profile == m_nav.profile && m_nav.status != "none")
        return;
    m_nav = {};
    m_nav.zone = zone;
    m_nav.key = key;
    m_nav.profile = profile;
    NavigationService* service = m_navService;
    if (!service || zone == 0)
    {
        m_nav.status = "missing";
        return;
    }
    if (auto cached = service->Find(key, profile))
    {
        m_nav.mesh = std::move(cached);
        m_nav.status = "ready";
        ++m_world.revision;
        return;
    }
    m_nav.status = "loading";
    auto result = std::make_shared<std::pair<std::shared_ptr<const NavMesh>, std::string>>();
    RunBlocking(
        std::format("bake {}", key),
        [service, key, profile, result] {
            try
            {
                result->first = service->Load(key, profile);
            }
            catch (const std::exception& ex)
            {
                result->second = ex.what();
            }
        },
        [this, zone, key, profile, result] {
            if (m_nav.zone != zone || m_nav.key != key || m_nav.profile != profile)
                return; // bu arada bölge değişti
            m_nav.mesh = result->first;
            m_nav.error = result->second;
            m_nav.status = m_nav.mesh ? "ready" : result->second.empty() ? "missing" : "error";
            if (m_nav.mesh)
                LOG_INFO("[{}] Harita bake'i hazır: bölge {} ({}, {} düğüm)", GetName(), zone,
                    profile.empty() ? "usko" : profile, m_nav.mesh->NodeCount());
            else if (!m_nav.error.empty())
                LOG_WARN("[{}] Harita bake'i okunamadı (bölge {}): {}", GetName(), zone, m_nav.error);
            else
                LOG_DEBUG("[{}] Bölge {} için bake yok ({}); yürüyüş düz çizgide", GetName(), zone,
                    profile.empty() ? "usko" : profile);
            ++m_world.revision;
            PublishWorld();
        });
}

void PlayerCharacter::MoveTo(const Position& target, std::string owner, MoveDone done)
{
    if (m_world.dead || (m_state.maxHp > 0 && m_state.hp <= 0))
    {
        StopMoving(false, "ölü");
        if (done)
            done(false, "ölü");
        return;
    }
    StopMoving(false, {}); // yeni hedef: dur paketi gönderilmeden rota değişir (istemcide de yeniden hedefleme)
    if (m_combat.sitting)
    {
        // Oturan karakter yürümeden önce kalkar
        SendGame(MakeSitPacket(false, m_world.isKo1298));
        m_combat.sitting = false;
    }
    m_motion.owner = std::move(owner);
    m_motion.target = target;
    m_motion.done = std::move(done);
    m_motion.lastError.clear();
    const uint64 request = ++m_motion.request;
    const Position from = m_world.pos;

    if (m_nav.status == "ready" && m_nav.mesh)
    {
        m_motion.pending = true;
        auto mesh = m_nav.mesh;
        auto path = std::make_shared<NavMesh::Path>();
        NavigationService* service = m_navService;
        auto filter = NavigationService::BlockFilter(service ? service->Blocks(m_nav.key) : nullptr);
        RunBlocking(
            "route",
            [mesh, from, target, path, filter] {
                *path = mesh->FindPath(from, target, kRouteSnap, filter);
                if (!path->found)
                    *path = mesh->FindPath(from, target, kRouteSnap * 3.f, filter);
            },
            [this, request, path, from, target] {
                if (request != m_motion.request || !m_motion.pending)
                    return; // iptal edildi veya yeni hedef geldi
                m_motion.pending = false;
                if (!path->found)
                {
                    // Bake boşluğu veya kenar spawn'da (NAV_NO_PATH) kilitlenmek yerine düz yürüyüşe düş
                    LOG_DEBUG("[{}] Rota bulunamadı ({}), düz yürüyüşe geçiliyor: ({:.1f}, {:.1f}) -> ({:.1f}, {:.1f})",
                        GetName(), path->failure, m_world.pos.x, m_world.pos.z, m_motion.target.x, m_motion.target.z);
                    Position end = target;
                    if (!std::isfinite(end.y) || end.y >= 1e29f)
                        end.y = from.y;
                    StartRoute({from, end}, "straight");
                    return;
                }
                StartRoute(std::move(path->points), "route");
            });
        return;
    }
    Position end = target;
    if (!std::isfinite(end.y) || end.y >= 1e29f)
        end.y = from.y;
    StartRoute({from, end}, "straight");
}

void PlayerCharacter::MoveToAny(std::vector<Position> candidates, std::function<bool(const Position& end)> accept, std::string owner, MoveDone done)
{
    if (candidates.empty())
    {
        if (done)
            done(false, "NAV_NO_PATH");
        return;
    }
    if (m_nav.status != "ready" || !m_nav.mesh)
    {
        MoveTo(candidates.front(), std::move(owner), std::move(done));
        return;
    }
    StopMoving(false, {});
    if (m_combat.sitting)
    {
        SendGame(MakeSitPacket(false, m_world.isKo1298));
        m_combat.sitting = false;
    }
    m_motion.owner = std::move(owner);
    m_motion.target = candidates.front();
    m_motion.done = std::move(done);
    m_motion.lastError.clear();
    m_motion.pending = true;
    const uint64 request = ++m_motion.request;
    const Position from = m_world.pos;
    auto mesh = m_nav.mesh;
    auto path = std::make_shared<NavMesh::Path>();
    auto chosen = std::make_shared<Position>();
    NavigationService* service = m_navService;
    auto filter = NavigationService::BlockFilter(service ? service->Blocks(m_nav.key) : nullptr);
    RunBlocking(
        "route",
        [mesh, from, candidates = std::move(candidates), accept = std::move(accept), path, chosen, filter] {
            NavMesh::Path best;
            best.failure = "NAV_NO_PATH";
            for (const auto& c : candidates)
            {
                NavMesh::Path p = mesh->FindPath(from, c, kRouteSnap, filter);
                if (!p.found || p.points.empty() || (accept && !accept(p.points.back())))
                    continue;
                best = std::move(p);
                *chosen = c;
                break;
            }
            *path = std::move(best);
        },
        [this, request, path, chosen] {
            if (request != m_motion.request || !m_motion.pending)
                return;
            m_motion.pending = false;
            if (!path->found)
            {
                m_motion.lastError = "NAV_APPROACH_UNREACHABLE";
                LOG_WARN("[{}] Çevresinde rota bulunamadı: ({:.1f}, {:.1f})", GetName(), m_motion.target.x, m_motion.target.z);
                if (auto cb = std::exchange(m_motion.done, {}))
                    cb(false, "NAV_APPROACH_UNREACHABLE");
                ++m_world.revision;
                PublishWorld();
                return;
            }
            m_motion.target = *chosen;
            StartRoute(std::move(path->points), "route");
        });
}

float PlayerCharacter::RunSpeed() const
{
    // Aktif hız buff'ları (1299 KoSkillRules::effective_speed): BUFF_SPEED (6: Swift/Sprint/Light Feet) ve BUFF_SPEED2 (40: yavaşlatma)
    const int64_t now = SteadyMs();
    auto buffSpeedPct = [&](uint8 buffType) -> int {
        const auto it = m_world.buffs.find(buffType);
        if (it == m_world.buffs.end())
            return 0;
        if (it->second.expiresAt > 0 && now > it->second.expiresAt + 3000)
            return 0;
        return it->second.moveSpeed;
    };
    const int a = buffSpeedPct(6) > 0 ? buffSpeedPct(6) : 100;
    const int b = buffSpeedPct(40) > 0 ? buffSpeedPct(40) : 100;
    const int low = std::min(a, b);
    const int effectivePct = std::clamp(low < 100 ? low : std::max(a, b), 10, 250);
    const float baseSpeed = kRunSpeed * (float(effectivePct) / 100.f);
    // Speed booster: koşu hızı oranla artar (eski ClientSession::setSpeedBooster)
    const auto& s = m_assistant.Profile().speed;
    return s.enabled ? baseSpeed * (1.f + float(s.percent) / 100.f) : baseSpeed;
}

void PlayerCharacter::StartRoute(std::vector<Position> points, const std::string& mode)
{
    m_motion.route = MoveRoute(std::move(points), RunSpeed());
    m_motion.mode = mode;
    if (m_motion.route.Empty())
    {
        m_motion.active = false;
        if (auto cb = std::exchange(m_motion.done, {}))
            cb(true, {});
        return;
    }
    m_motion.active = true;
    m_motion.lastTick = SteadyMs();
    const Position current = m_motion.route.Current();
    if (auto packet = m_motion.cadence.Send(true, false, current, m_motion.route.Predicted(), m_motion.route.Speed(), m_world.isKo1298))
        SendGame(*packet);
    LOG_DEBUG("[{}] Yürüyüş ({}, {}): {:.1f} m, {} köşe", GetName(), m_motion.owner, mode, m_motion.route.Distance(),
        m_motion.route.Turns().size());
    ++m_world.revision;
}

void PlayerCharacter::StopMoving(bool stopPacket, const std::string& reason)
{
    const bool wasMoving = m_motion.active;
    ++m_motion.request;
    m_motion.pending = false;
    m_motion.active = false;
    if (wasMoving && stopPacket)
        if (auto packet = m_motion.cadence.Send(false, false, m_world.pos, m_world.pos, 0, m_world.isKo1298))
            SendGame(*packet);
    if (!stopPacket)
        m_motion.cadence = {}; // sunucu konumu belirledi: sonraki yürüyüş yeni "başla" ile açılır
    if (auto cb = std::exchange(m_motion.done, {}))
        cb(false, reason.empty() ? "iptal" : reason);
    if (wasMoving)
        ++m_world.revision;
}

void PlayerCharacter::TickMovement(int64_t nowMs)
{
    if (!m_motion.active)
        return;
    const double dt = std::clamp((nowMs - m_motion.lastTick) / 1000.0, 0.0, kMaxStep);
    m_motion.lastTick = nowMs;
    auto& route = m_motion.route;
    const Position current = route.Advance(dt);
    m_world.pos = current;
    ++m_world.revision;
    if (route.Finished())
    {
        m_world.pos = route.Destination();
        m_motion.active = false;
        if (auto packet = m_motion.cadence.Send(false, false, m_world.pos, m_world.pos, 0, m_world.isKo1298))
            SendGame(*packet);
        if (auto cb = std::exchange(m_motion.done, {}))
            cb(true, {});
        return;
    }
    // Hız artınca devam paketleri de sıklaşır (oranın karekökü)
    const double cadence = std::sqrt(double(route.Speed()) / kRunSpeed);
    if (auto packet = m_motion.cadence.Tick(dt * cadence, current, route.Forward(), route.Predicted(), route.Speed(), m_world.isKo1298))
        SendGame(*packet);
}

nlohmann::json PlayerCharacter::MovementJson() const
{
    nlohmann::json navigation = {{"status", m_nav.status}, {"zone", m_nav.zone}, {"bake", m_nav.key}};
    if (!m_nav.profile.empty())
        navigation["profile"] = m_nav.profile;
    if (m_nav.mesh)
        navigation["nodes"] = m_nav.mesh->NodeCount();
    if (!m_nav.error.empty())
        navigation["error"] = m_nav.error;
    nlohmann::json movement = {{"moving", m_motion.active}, {"pending", m_motion.pending}};
    if (m_motion.active || m_motion.pending)
    {
        movement["owner"] = m_motion.owner;
        movement["mode"] = m_motion.mode;
        movement["target"] = Vec(m_motion.target);
        movement["remaining"] = std::round(m_motion.route.Remaining() * 10) / 10;
    }
    if (!m_motion.lastError.empty())
        movement["lastError"] = m_motion.lastError;
    return {{"navigation", std::move(navigation)}, {"movement", std::move(movement)}};
}

nlohmann::json PlayerCharacter::RouteJson() const
{
    // [[x, z], ...]: şimdiki konumdan sonraki köşeler; en fazla 64 nokta (fazlası atlanır, hedef korunur)
    nlohmann::json points = nlohmann::json::array();
    if (m_motion.active && !m_motion.route.Empty())
    {
        const auto& turns = m_motion.route.Turns();
        const size_t first = std::min(m_motion.route.Segment() + 1, turns.size() - 1);
        const size_t count = turns.size() - first, step = (count + 63) / 64;
        auto add = [&](const Position& p) { points.push_back({std::round(p.x * 10) / 10, std::round(p.z * 10) / 10}); };
        for (size_t i = first; i + 1 < turns.size(); i += step)
            add(turns[i]);
        add(turns.back());
    }
    return {{"route", std::move(points)}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionMoveTo(const nlohmann::json& args)
{
    auto number = [&](const char* key) -> float {
        const auto v = args.value(key, nlohmann::json());
        if (!v.is_number())
            throw std::runtime_error(std::format("{} sayı olmalı", key));
        return v.get<float>();
    };
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    if (!m_world.positionKnown)
        throw std::runtime_error("Karakterin konumu henüz bilinmiyor");
    Position target{number("x"), args.contains("y") ? number("y") : 1e30f, number("z")};
    if (target.x < 0 || target.z < 0 || target.x > 6553 || target.z > 6553)
        throw std::runtime_error("Hedef koordinat aralık dışında");
    if (m_nav.mesh && !m_nav.mesh->Contains(target.x, target.z))
        throw std::runtime_error("Hedef harita sınırları dışında");
    MoveTo(target, "manual");
    return {{"mode", m_motion.pending ? "route" : m_motion.mode}, {"navigation", m_nav.status}};
}

nlohmann::json PlayerCharacter::ActionMoveStop(const nlohmann::json&)
{
    const bool moving = IsMoving();
    StopMoving(true, "durduruldu");
    return {{"stopped", moving}};
}
