#include "Game/PlayerManager.h"
#include "Core/Logger.h"

std::shared_ptr<PlayerCharacter> PlayerManager::Add(const std::string& name, std::string* error)
{
    if (name.empty())
    {
        if (error)
            *error = "Oyuncu adı boş olamaz";
        return nullptr;
    }

    std::lock_guard lock(m_mutex);
    if (m_players.contains(name))
    {
        if (error)
            *error = "Bu isimde bir oyuncu zaten var: " + name;
        return nullptr;
    }
    int limit = m_maxPlayers;
    if (limit > 0 && m_players.size() >= static_cast<size_t>(limit))
    {
        if (error)
            *error = std::format("Manager karakter kapasitesi dolu ({})", limit);
        return nullptr;
    }

    auto player = std::make_shared<PlayerCharacter>(m_io, name);
    player->SetConnectTimeout(m_connectTimeout);
    player->SetWorkPool(m_workPool);
    player->SetNavigation(m_navigation);
    // Lider modu: aynı Manager'daki karakterin yayınladığı hedef (karakter adıyla)
    player->SetPeerTargetLookup([this](const std::string& characterName) -> int32 {
        for (const auto& other : All())
            if (other->GetInfo().characterName == characterName)
                return other->PublicTarget();
        return -1;
    });
    player->SetPeerPosLookup([this](const std::string& characterName, uint16 zone) -> std::optional<Position> {
        for (const auto& other : All())
        {
            if (other->GetStage() != PlayerStage::InGame || other->GetInfo().characterName != characterName)
                continue;
            const auto pub = other->GetPublicPosition();
            if (pub.valid && pub.zone == zone)
                return pub.pos;
        }
        return std::nullopt;
    });
    player->SetPeerTripLookup([this](const std::string& characterName) -> bool {
        for (const auto& other : All())
            if (other->GetStage() == PlayerStage::InGame && other->GetInfo().characterName == characterName)
                return other->IsOnServiceTrip();
        return false;
    });
    // Aynı Manager'daki karakterler arası anlık atomik kutu kilidi (chat gecikmesi olmadan çift/boş kutu engeli)
    auto steadyMs = []() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    auto bundleKey = [](uint16 zone, uint32 bundleId) -> uint64_t {
        return (uint64_t(zone) << 32) | uint64_t(bundleId);
    };
    PlayerCharacter::PeerLootCoord lootCoord;
    lootCoord.tryClaim = [this, steadyMs, bundleKey](uint16 zone, uint32 bundleId, uint32 selfId) -> bool {
        const int64_t now = steadyMs();
        std::lock_guard<std::mutex> lock(m_lootMutex);
        if (m_bundleLocks.size() > 256)
            std::erase_if(m_bundleLocks, [&](const auto& e) { return now > e.second.until; });
        const uint64_t key = bundleKey(zone, bundleId);
        auto it = m_bundleLocks.find(key);
        if (it != m_bundleLocks.end() && now <= it->second.until)
        {
            if (it->second.retired)
                return false;
            if (it->second.owner != 0 && it->second.owner != selfId)
                return false;
        }
        m_bundleLocks[key] = {selfId, now + 15000, false};
        return true;
    };
    lootCoord.release = [this, bundleKey](uint16 zone, uint32 bundleId, uint32 selfId) {
        std::lock_guard<std::mutex> lock(m_lootMutex);
        auto it = m_bundleLocks.find(bundleKey(zone, bundleId));
        if (it != m_bundleLocks.end() && !it->second.retired && it->second.owner == selfId)
            m_bundleLocks.erase(it);
    };
    lootCoord.retire = [this, steadyMs, bundleKey](uint16 zone, uint32 bundleId) {
        const int64_t now = steadyMs();
        std::lock_guard<std::mutex> lock(m_lootMutex);
        m_bundleLocks[bundleKey(zone, bundleId)] = {0, now + 120000, true};
    };
    lootCoord.isRetired = [this, steadyMs, bundleKey](uint16 zone, uint32 bundleId) -> bool {
        const int64_t now = steadyMs();
        std::lock_guard<std::mutex> lock(m_lootMutex);
        auto it = m_bundleLocks.find(bundleKey(zone, bundleId));
        return it != m_bundleLocks.end() && it->second.retired && now <= it->second.until;
    };
    player->SetPeerLootCoord(std::move(lootCoord));
    player->SetPeerCheck([this](const std::string& characterName) {
        for (const auto& other : All())
            if (other->GetInfo().characterName == characterName)
                return true;
        return false;
    });
    player->SetStageListener(m_stageListener);
    m_players.emplace(name, player);
    LOG_INFO("Oyuncu eklendi: {}", name);
    return player;
}

bool PlayerManager::Remove(const std::string& name)
{
    std::shared_ptr<PlayerCharacter> player;
    {
        std::lock_guard lock(m_mutex);
        auto it = m_players.find(name);
        if (it == m_players.end())
            return false;
        player = std::move(it->second);
        m_players.erase(it);
    }

    player->SetStageListener(nullptr);
    player->Disconnect();
    LOG_INFO("Oyuncu silindi: {}", name);
    return true;
}

std::shared_ptr<PlayerCharacter> PlayerManager::Find(const std::string& name) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_players.find(name);
    return it == m_players.end() ? nullptr : it->second;
}

std::vector<std::shared_ptr<PlayerCharacter>> PlayerManager::All() const
{
    std::lock_guard lock(m_mutex);
    std::vector<std::shared_ptr<PlayerCharacter>> players;
    players.reserve(m_players.size());
    for (const auto& [name, player] : m_players)
        players.push_back(player);
    return players;
}

size_t PlayerManager::Count() const
{
    std::lock_guard lock(m_mutex);
    return m_players.size();
}

void PlayerManager::DisconnectAll()
{
    for (auto& player : All())
        player->Disconnect();
}

void PlayerManager::SetStageListener(PlayerCharacter::StageListener listener)
{
    std::lock_guard lock(m_mutex);
    m_stageListener = listener;
    for (auto& [name, player] : m_players)
        player->SetStageListener(listener);
}

nlohmann::json PlayerManager::ToJson() const
{
    nlohmann::json list = nlohmann::json::array();
    for (const auto& player : All())
        list.push_back(player->ToJson());
    return list;
}
