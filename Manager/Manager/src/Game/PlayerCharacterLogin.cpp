// ============================================================================
//  Otomatik giriş (Connect) akışı. ManagerApp Character::flow'un asenkron karşılığı:
//
//   Lobi:  [port taraması 15100-15115] -> F2 anahtar -> F3 giriş -> F5 sunucu listesi -> FD
//   Oyun:  2B versiyon/anahtar -> WIZ_LOGIN -> WIZ_LOADING_LOGIN + WIZ_ALLCHAR_INFO_REQ
//          -> WIZ_SEL_CHAR -> WIZ_GAMESTART 1 -> WIZ_GAMESTART 2 (+ kısayol isteği) -> oyunda
//
//  Bekleme döngüsü yerine her adım bir paketle (Recv*) ilerler; her adımın zaman aşımı vardır.
//  Tüm fonksiyonlar holder strand'i üzerinde çalışır.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Data/GameData.h"
#include "Net/Cryption.h"
#include "Net/GamePacketCodec.h"
#include "Net/X3Protocol.h"

#include <algorithm>
#include <future>
#include <map>
#include <set>

// İstemci açılışından beri geçen süre (WIZ_SPEEDHACK_CHECK)
static const auto kProcessStart = std::chrono::steady_clock::now();

static double SecondsSinceStart()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - kProcessStart).count();
}

static std::string AsciiLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(c < 128 ? std::tolower(c) : c);
    });
    return text;
}

static std::mutex g_lobbyPortMutex;
static std::map<std::string, uint16> g_lobbyPorts; // host -> bulunan lobi portu
static std::set<std::string> g_scanningHosts;      // portu şu an taranan host'lar (ManagerApp: aynı anda tek tarayıcı)

uint16 PlayerCharacter::CachedLobbyPort(const std::string& host)
{
    std::lock_guard lock(g_lobbyPortMutex);
    auto it = g_lobbyPorts.find(host);
    return it == g_lobbyPorts.end() ? 0 : it->second;
}

void PlayerCharacter::SetCachedLobbyPort(const std::string& host, uint16 port)
{
    std::lock_guard lock(g_lobbyPortMutex);
    if (port)
        g_lobbyPorts[host] = port;
    else
        g_lobbyPorts.erase(host);
}

// ------------------------------------------------------------------------------------------------

bool PlayerCharacter::StartLogin(LoginSettings settings, std::string* error)
{
    auto fail = [error](std::string message) {
        if (error)
            *error = std::move(message);
        return false;
    };
    if (settings.loginHost.empty())
        return fail("Login sunucusu adresi gerekli");
    if (settings.account.empty() || settings.account.size() > 64)
        return fail("Account 1-64 karakter olmalı");
    if (settings.password.empty())
        return fail("Şifre gerekli");
    if (settings.protocol.x3Enabled && !X3Protocol::ValidGuid(settings.hwid))
        return fail("X3 aktifken HWID 35 karakter olmalı (xxxxxxxx-xxxx-xxxx-xxxxxxxxxxxxxxxx; harf, rakam, tire)");
    if (settings.gamePort == 0)
        return fail("Game portu geçersiz");
    if (settings.heartbeat.count() <= 0)
        settings.heartbeat = std::chrono::seconds(10);

    if (GetStage() != PlayerStage::Offline)
        return fail(std::format("Oyuncu zaten aktif (aşama: {}). Önce bağlantıyı kesin.", ToString(GetStage())));
    const LoginStep step = m_loginStep;
    if (step != LoginStep::Idle && step != LoginStep::Failed)
        return fail(std::format("Giriş zaten sürüyor (adım: {})", ToString(step)));

    SetLoginStep(LoginStep::LobbyConnect); // aynı anda ikinci StartLogin'i engeller
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, settings = std::move(settings)]() mutable {
        if (auto self = weak.lock())
        {
            ThreadPool::BusyScope busy(self->GetName());
            static_cast<PlayerCharacter*>(self.get())->BeginLogin(std::move(settings));
        }
    });
    return true;
}

void PlayerCharacter::BeginLogin(LoginSettings settings, std::string passwordToken)
{
    ++m_flowGeneration;
    m_loginTimer.cancel();
    m_heartbeatTimer.cancel();

    m_flow = {};
    m_creation = {};
    m_state = {};
    m_failedStep = LoginStep::Idle;
    m_loginAccepted = false;
    ResetCaptcha();
    if (!passwordToken.empty())
        m_flow.passwordToken = std::move(passwordToken);
    else if (settings.protocol.passwordMode == PasswordMode::Plain)
        m_flow.passwordToken = settings.password;
    else
        m_flow.passwordToken = Cryption::MakePasswordToken(settings.password);
    std::fill(settings.password.begin(), settings.password.end(), '\0');
    settings.password.clear();
    m_flow.settings = std::move(settings);
    const bool isKo1298 = m_flow.settings.protocol.IsKo1298();
    m_state.isKo1298 = isKo1298;
    m_world.isKo1298 = isKo1298;
    m_social.SetKo1298(isKo1298);
    {
        std::lock_guard lock(m_errorMutex);
        m_loginError.clear();
    }
    SetStatus("Giriş başlatıldı", "idle");
    if (m_flow.settings.protocol.x3Enabled)
        StartX3();
    else
    {
        StopX3();
        ContinueToLobby();
    }
}

// ------------------------------------------------------------------------------------------------
// X3: hesabın HWID'i X3 sunucusunda onaylanmadan lobiye bile bağlanılmaz (ManagerApp waitForGuid).
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::StartX3()
{
    StopX3();
    SetLoginStep(LoginStep::X3Approval);
    SetStatus("X3 HWID onayı bekleniyor", "idle");

    const uint64 generation = m_flowGeneration;
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    // İşleyiciler karakterin strand'inde çalışır; akış yeniden başladıysa eski istemcinin olayları yok sayılır.
    auto player = [weak, generation]() -> PlayerCharacter* {
        auto self = weak.lock();
        if (!self)
            return nullptr;
        auto* p = static_cast<PlayerCharacter*>(self.get());
        return p->m_flowGeneration == generation ? p : nullptr;
    };

    X3Client::Handlers handlers;
    handlers.onApproved = [player](uint64 x3Generation, const std::string& guid) {
        auto* p = player();
        if (!p || p->m_loginStep != LoginStep::X3Approval)
            return;
        ThreadPool::BusyScope busy(p->GetName());
        p->m_flow.x3Generation = x3Generation;
        p->m_x3Approved = true;
        LOG_INFO("[{}] HWID X3 tarafından onaylandı: {}", p->GetName(), guid);
        p->ContinueToLobby();
    };
    handlers.onRejected = [player](const std::string& reason) {
        if (auto* p = player())
        {
            ThreadPool::BusyScope busy(p->GetName());
            // ManagerApp yeni GUID üretirdi; burada HWID hesaba bağlıdır, yenisi panelden atanır.
            p->FailLogin(std::format("HWID reddedildi ({}). Hesaba yeni bir HWID ataması yapın.", reason), true);
        }
    };
    handlers.onDisconnected = [player](const std::string& reason, bool wasApproved) {
        auto* p = player();
        if (!p)
            return;
        ThreadPool::BusyScope busy(p->GetName());
        p->m_x3Approved = false;
        const LoginStep step = p->m_loginStep;
        if (wasApproved && step != LoginStep::Idle && step != LoginStep::Failed)
            p->FailLogin("X3 onayı kayboldu; oyun oturumu kapatıldı: " + reason, true);
        else if (step == LoginStep::X3Approval)
            p->SetStatus("X3 bağlantısı bekleniyor: " + reason + " (5 sn sonra tekrar)", "warn");
    };
    handlers.onResponse = [player](const X3Response& response) {
        if (auto* p = player())
        {
            ThreadPool::BusyScope busy(p->GetName());
            p->OnX3Response(response);
        }
    };

    m_x3 = std::make_shared<X3Client>(GetStrand(), m_flow.settings.x3, GetName());
    m_x3->SetHandlers(std::move(handlers));
    try
    {
        LOG_INFO("[{}] X3 sunucusuna bağlanılıyor {}:{}", GetName(), m_flow.settings.x3.host, m_flow.settings.x3.port);
        m_x3->Start(m_flow.settings.hwid); // sabit GUID: reddedilirse yenisi denenmez
    }
    catch (const std::exception& ex)
    {
        FailLogin(std::string("X3 başlatılamadı: ") + ex.what(), true);
    }
}

void PlayerCharacter::StopX3()
{
    m_x3Approved = false;
    if (!m_x3)
        return;
    // Bu çağrı X3 istemcisinin kendi işleyicisinin içinden gelebilir; nesne o işleyici bitene kadar yaşamalı.
    auto x3 = std::move(m_x3);
    x3->Stop();
    asio::post(GetStrand(), [x3] {});
}

bool PlayerCharacter::X3SessionValid() const
{
    if (!m_flow.settings.protocol.x3Enabled)
        return true;
    // ManagerApp MakeX3AuthenticatedLoginPacket koşulları
    return m_x3 && m_x3->Approved() && m_flow.x3Generation != 0 && m_x3->Generation() == m_flow.x3Generation
        && X3Protocol::ValidGuid(m_flow.settings.hwid) && m_x3->Guid() == m_flow.settings.hwid;
}

void PlayerCharacter::ContinueToLobby()
{
    const auto& s = m_flow.settings;
    uint16 port = s.loginPort ? s.loginPort : CachedLobbyPort(s.loginHost);
    m_flow.scanning = port == 0;
    if (m_flow.scanning)
    {
        // Aynı anda yalnızca bir karakter tarar; diğerleri bekleyip sonucu önbellekten alır.
        {
            std::lock_guard lock(g_lobbyPortMutex);
            if (!m_flow.scanOwner && g_scanningHosts.contains(s.loginHost))
            {
                SetLoginStep(LoginStep::LobbyConnect);
                SetStatus("Başka bir karakter lobi portunu tarıyor, bekleniyor", "idle");
                ArmLoginTimer(std::chrono::milliseconds(300), FlowWait::ScanWait);
                return;
            }
            g_scanningHosts.insert(s.loginHost);
            m_flow.scanOwner = true;
        }
        LOG_INFO("[{}] Lobi portu aranıyor {}:{}-{}", GetName(), s.loginHost, kLobbyPortFirst, kLobbyPortLast);
        port = kLobbyPortFirst;
    }
    ConnectLobby(port);
}

void PlayerCharacter::ReleaseLobbyScan()
{
    if (!m_flow.scanOwner)
        return;
    std::lock_guard lock(g_lobbyPortMutex);
    g_scanningHosts.erase(m_flow.settings.loginHost);
    m_flow.scanOwner = false;
}

void PlayerCharacter::ConnectLobby(uint16 port)
{
    const auto& s = m_flow.settings;
    m_flow.lobbyPort = port;
    SetLoginStep(LoginStep::LobbyConnect);
    SetStage(PlayerStage::LoginConnecting);
    if (!m_flow.scanning)
        LOG_INFO("[{}] Login sunucusuna bağlanılıyor {}:{}{}", GetName(), s.loginHost, port,
            s.proxy.Enabled() ? " (proxy " + s.proxy.ToString() + ")" : "");
    OpenSocket(LoginSlot, s.loginHost, port, s.proxy,
        m_flow.scanning ? std::optional(std::chrono::milliseconds(1200)) : std::nullopt,
        s.protocol.transport);
}

void PlayerCharacter::NextLobbyPort(const char* reason)
{
    m_loginTimer.cancel();
    CloseLogin();
    if (m_flow.lobbyPort < kLobbyPortLast)
    {
        LOG_DEBUG("[{}] Lobi portu {} uygun değil ({})", GetName(), m_flow.lobbyPort, reason);
        ConnectLobby(static_cast<uint16>(m_flow.lobbyPort + 1));
        return;
    }
    ReleaseLobbyScan();
    FailLogin(std::format("Lobi portu bulunamadı ({}-{})", kLobbyPortFirst, kLobbyPortLast));
}

// "Aile|Kanal" kaydında aile adı; tek parça adda adın kendisi
static std::string ServerFamily(const ServerEntry& e)
{
    return e.namePrefix.empty() ? e.name : e.namePrefix;
}

static bool SameText(const std::string& a, const std::string& b)
{
    return AsciiLower(a) == AsciiLower(b);
}

void PlayerCharacter::SelectServer(const std::string& rejectNote)
{
    const auto& s = m_flow.settings;
    const auto& servers = m_flow.servers;
    if (servers.empty())
    {
        if (!s.loginPort)
            SetCachedLobbyPort(s.loginHost, 0); // sonraki denemede portu yeniden tara
        FailLogin("Login sunucusu sunucu listesi döndürmedi");
        return;
    }

    std::string note = rejectNote;
    if (!m_flow.askServer && (!s.serverName.empty() || !s.channelName.empty()))
    {
        for (const auto& server : servers)
        {
            if ((s.serverName.empty() || SameText(ServerFamily(server), s.serverName))
                && (s.channelName.empty() || SameText(server.name, s.channelName)))
            {
                ConnectToServer(server);
                return;
            }
        }
        note = std::format("Hesaptaki sunucu/kanal listede yok: {} / {}", s.serverName, s.channelName);
    }

    // Listede tek sunucu varsa kullanıcıyı bekletmeden otomatik seç; çoklu sunucuda seçim sun
    if (servers.size() == 1)
    {
        LOG_INFO("[{}] Tek sunucu var ({} / {}), otomatik seçiliyor", GetName(), ServerFamily(servers[0]), servers[0].name);
        ConnectToServer(servers[0]);
        return;
    }
    if (!note.empty())
        LOG_WARN("[{}] {}; seçim isteniyor", GetName(), note);

    // Çoklu sunucu ve eşleşme yok: liste Web'e gösterilir, seçim beklenir.
    nlohmann::json list = nlohmann::json::array();
    for (size_t i = 0; i < servers.size(); ++i)
    {
        const auto& e = servers[i];
        list.push_back({
            {"index", i},
            {"server", ServerFamily(e)},
            {"channel", e.name},
            {"population", e.population},
            // ManagerApp doluluk ölçüsü: 90 kişide bir çubuk, en fazla 11
            {"band", e.IsAvailable() ? std::min(e.population / 90, 11) : -1},
            {"maxBand", 11},
            {"raw", {e.serverId, e.groupId, e.playerCap, e.freePlayerCap, e.unknown8[0], e.unknown8[1]}},
            {"available", e.IsAvailable()},
            {"karusKing", e.karusKing},
            {"karusNotice", e.karusNotice},
            {"elmoradKing", e.elmoradKing},
            {"elmoradNotice", e.elmoradNotice},
        });
    }
    AskForChoice(LoginStep::ServerSelect, {{"servers", std::move(list)}}, note);
}

bool PlayerCharacter::ChooseServer(int index, std::string* error)
{
    if (m_loginStep != LoginStep::ServerSelect)
    {
        if (error)
            *error = std::format("Sunucu seçimi beklenmiyor (adım: {})", ToString(GetLoginStep()));
        return false;
    }
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, index] {
        auto self = weak.lock();
        if (!self)
            return;
        ThreadPool::BusyScope busy(self->GetName());
        auto* p = static_cast<PlayerCharacter*>(self.get());
        if (p->m_loginStep != LoginStep::ServerSelect)
            return;
        if (index < 0 || static_cast<size_t>(index) >= p->m_flow.servers.size())
        {
            LOG_WARN("[{}] Geçersiz sunucu seçimi: {}", p->GetName(), index);
            return;
        }
        p->ConnectToServer(p->m_flow.servers[static_cast<size_t>(index)]);
    });
    return true;
}

void PlayerCharacter::ConnectToServer(const ServerEntry& server)
{
    m_flow.chosenServer = ServerFamily(server);
    m_flow.chosenChannel = server.name;
    const auto& s = m_flow.settings;
    ClearChoices();
    LOG_INFO("[{}] Seçilen sunucu: {} / {} ({})", GetName(), ServerFamily(server), server.name, server.publicIp);
    UpdateInfo([&](CharacterInfo& info) { info.zone = ServerFamily(server) + " / " + server.name; });

    // FD: USKO lobi oturumunu onayla. 1298'de FD gönderilmez.
    if (!s.protocol.IsKo1298() && GetSocketInfo(LoginSlot).connected)
        SendLogin(Packet(OP_FD));
    if (GetStage() != PlayerStage::LoginAuthorized)
        MarkLoginAuthorized();

    const std::string host = (s.protocol.gameHostFixed && !s.protocol.gameHost.empty()) ? s.protocol.gameHost : server.publicIp;
    m_loginTimer.cancel();
    ++m_flow.gameGeneration;
    SetLoginStep(LoginStep::GameConnect);
    std::string error;
    if (!ConnectGame(host, s.gamePort, s.proxy, &error))
        FailLogin(error);
}

void PlayerCharacter::SelectCharacter()
{
    const auto& s = m_flow.settings;
    std::string note;
    if (!s.characterName.empty())
    {
        for (const auto& slot : m_flow.characters)
        {
            if (!slot.name.empty() && (SameText(slot.displayName, s.characterName) || slot.name == s.characterName))
            {
                SelectCharacterSlot(slot);
                return;
            }
        }
        note = "Hesaptaki karakter listede yok: " + s.characterName;
        LOG_WARN("[{}] {}; seçim isteniyor", GetName(), note);
    }

    nlohmann::json list = nlohmann::json::array();
    for (const auto& slot : m_flow.characters)
    {
        if (slot.name.empty())
            continue;
        list.push_back({
            {"slot", slot.slot},
            {"name", slot.displayName},
            {"level", slot.level},
            {"race", slot.race},
            {"classId", slot.classId},
            {"zone", slot.zone},
        });
    }
    // Boş slotlar karakter oluşturma için gösterilir (hesapta hiç karakter yoksa da seçim ekranı açılır).
    const int slotCount = s.protocol.IsKo1298() ? 3 : 4;
    nlohmann::json slots = nlohmann::json::array();
    for (int i = 0; i < slotCount; ++i)
    {
        const auto it = std::find_if(m_flow.characters.begin(), m_flow.characters.end(), [i](const CharacterSlot& c) { return c.slot == i; });
        const bool empty = it == m_flow.characters.end() || it->name.empty();
        slots.push_back({{"slot", i}, {"empty", empty}, {"name", empty ? "" : it->displayName}});
    }
    AskForChoice(LoginStep::CharacterChoose,
        {{"characters", std::move(list)}, {"slots", std::move(slots)}, {"creation", m_creation.ToJson(m_flow.settings.protocol.IsKo1298())}}, note);
}

void PlayerCharacter::AskNation(const std::string& note)
{
    nlohmann::json nations = nlohmann::json::array();
    for (const auto& [nation, name] : GameData::Get().nations)
        nations.push_back({{"nation", nation}, {"name", name}});
    AskForChoice(LoginStep::NationSelect, {{"nations", std::move(nations)}, {"creation", m_creation.ToJson(m_flow.settings.protocol.IsKo1298())}}, note);
}

void PlayerCharacter::CreationResult(const std::string& operation, unsigned status, bool success, const std::string& message)
{
    m_creation.result = {{"operation", operation}, {"status", status}, {"success", success}, {"message", message}};
    std::lock_guard lock(m_errorMutex);
    if (m_choices.is_object() && m_choices.contains("creation"))
        m_choices["creation"] = m_creation.ToJson(m_flow.settings.protocol.IsKo1298());
}

// Komut thread'inden strand'de iş çalıştırır ve sonucunu (hata metni, boşsa başarı) bekler.
std::string PlayerCharacter::RunOnStrand(const std::function<std::string()>& work)
{
    if (GetStrand().running_in_this_thread())
        return work();
    auto promise = std::make_shared<std::promise<std::string>>();
    auto future = promise->get_future();
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, work, promise] {
        auto self = weak.lock();
        if (!self)
        {
            promise->set_value("Oyuncu kaldırıldı");
            return;
        }
        ThreadPool::BusyScope busy(self->GetName());
        try
        {
            promise->set_value(work());
        }
        catch (const std::exception& ex)
        {
            promise->set_value(ex.what());
        }
    });
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        return "Karakter meşgul, işlem zaman aşımına uğradı";
    return future.get();
}

bool PlayerCharacter::ChooseNation(int nation, std::string* error)
{
    const std::string result = RunOnStrand([this, nation]() -> std::string {
        if (m_loginStep != LoginStep::NationSelect)
            return std::format("Ulus seçimi beklenmiyor (adım: {})", ToString(GetLoginStep()));
        if (m_creation.pending)
            return "Önceki işlemin yanıtı bekleniyor";
        try
        {
            Packet packet = MakeSelectNationPacket(static_cast<uint8>(nation));
            m_creation.pending = true;
            m_creation.pendingOpcode = WIZ_SEL_NATION;
            CreationResult("nation", 0, false, "");
            m_creation.result["pending"] = true;
            SendGame(packet);
            ArmLoginTimer(std::chrono::seconds(15), FlowWait::CreationReply);
            return {};
        }
        catch (const CreationError& ex)
        {
            return ex.what();
        }
    });
    if (!result.empty() && error)
        *error = result;
    return result.empty();
}

bool PlayerCharacter::BackToServerSelect(std::string* error)
{
    const std::string result = RunOnStrand([this]() -> std::string {
        const LoginStep step = m_loginStep;
        if (step != LoginStep::NationSelect && step != LoginStep::CharacterChoose)
            return std::format("Geri dönülecek seçim ekranı yok (adım: {})", ToString(step));
        if (m_flow.servers.empty())
            return "Sunucu listesi yok";
        ReturnToServerSelect({});
        return {};
    });
    if (!result.empty() && error)
        *error = result;
    return result.empty();
}

bool PlayerCharacter::CreateCharacter(nlohmann::json payload, std::string* error)
{
    const std::string result = RunOnStrand([this, payload = std::move(payload)]() -> std::string {
        if (m_loginStep != LoginStep::CharacterChoose)
            return std::format("Karakter oluşturma beklenmiyor (adım: {})", ToString(GetLoginStep()));
        if (m_creation.pending)
            return "Önceki işlemin yanıtı bekleniyor";
        try
        {
            Packet packet = MakeNewCharacterPacket(payload, m_creation.nation, m_flow.characters, m_flow.settings.protocol.IsKo1298());
            m_creation.pending = true;
            m_creation.pendingOpcode = WIZ_NEW_CHAR;
            CreationResult("create", 0, false, "");
            m_creation.result["pending"] = true;
            LOG_INFO("[{}] WIZ_NEW_CHAR: nation={} slot={} '{}' race={} class={} face={} hair={}", GetName(),
                int(m_creation.nation), payload.value("slot", 0), payload.value("name", std::string()),
                payload.value("race", 0), payload.value("classId", 0), payload.value("face", 0), payload.value("hair", 0));
            SendGame(packet);
            ArmLoginTimer(std::chrono::seconds(15), FlowWait::CreationReply);
            return {};
        }
        catch (const CreationError& ex)
        {
            const std::string message = ex.GetStatus() ? CreationErrorText(ex.GetStatus(), ex.what()) : std::string(ex.what());
            CreationResult("create", ex.GetStatus(), false, message);
            return message;
        }
    });
    if (!result.empty() && error)
        *error = result;
    return result.empty();
}

bool PlayerCharacter::ChooseCharacter(int slot, std::string* error)
{
    if (m_loginStep != LoginStep::CharacterChoose)
    {
        if (error)
            *error = std::format("Karakter seçimi beklenmiyor (adım: {})", ToString(GetLoginStep()));
        return false;
    }
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, slot] {
        auto self = weak.lock();
        if (!self)
            return;
        ThreadPool::BusyScope busy(self->GetName());
        auto* p = static_cast<PlayerCharacter*>(self.get());
        if (p->m_loginStep != LoginStep::CharacterChoose)
            return;
        for (const auto& c : p->m_flow.characters)
        {
            if (c.slot == slot && !c.name.empty())
            {
                p->SelectCharacterSlot(c);
                return;
            }
        }
        LOG_WARN("[{}] Geçersiz karakter seçimi: slot {}", p->GetName(), slot);
    });
    return true;
}

void PlayerCharacter::SelectCharacterSlot(const CharacterSlot& slot)
{
    const auto& s = m_flow.settings;
    ClearChoices();
    const int zone = s.zoneOverride ? s.zoneOverride : slot.zone;
    if (zone <= 0 || zone > 32767)
    {
        FailLogin(std::format("Karakterin bölgesi geçersiz ({})", zone));
        return;
    }

    m_flow.character = slot;
    const CharacterSlot& pick = m_flow.character;
    LOG_INFO("[{}] WIZ_SEL_CHAR: '{}' zone={}", GetName(), pick.displayName, zone);
    UpdateInfo([&](CharacterInfo& info) {
        info.level = pick.level;
        info.characterName = pick.displayName;
    });

    SetLoginStep(LoginStep::CharacterSelect);
    if (s.protocol.IsKo1298())
        SendGame(MakeSelectCharacterPacket1298(s.account, pick.name, 1, static_cast<uint8>(zone)));
    else
        SendGame(MakeSelectCharacterPacket(s.account, pick.name, static_cast<uint16>(zone)));
    ArmLoginTimer(std::chrono::seconds(10));
}

void PlayerCharacter::AskForChoice(LoginStep step, nlohmann::json choices, const std::string& note)
{
    choices["note"] = note;
    {
        std::lock_guard lock(m_errorMutex);
        m_choices = std::move(choices);
    }
    SetLoginStep(step);
    const char* text = step == LoginStep::ServerSelect ? "Sunucu seçimi bekleniyor"
        : step == LoginStep::NationSelect ? "Ulus seçimi bekleniyor" : step == LoginStep::Otp ? "OTP kodu bekleniyor"
        : "Karakter seçimi bekleniyor";
    SetStatus(text, "warn");
    LOG_INFO("[{}] {}", GetName(), text);
    ArmLoginTimer(std::chrono::minutes(5)); // bağlantı açık bekler; seçim gelmezse giriş durur
}

void PlayerCharacter::ClearChoices()
{
    std::lock_guard lock(m_errorMutex);
    m_choices = nlohmann::json::object();
}

// ManagerApp refreshLoginCharacters: WIZ_LOADING_LOGIN (bir kez) -> 150 ms -> WIZ_ALLCHAR_INFO_REQ, liste 10 sn beklenir.
void PlayerCharacter::RequestCharacterList()
{
    // ManagerApp: ulusu olmayan hesap karakter listesini istemeden önce ulus seçimine girer.
    if (m_creation.nation == 0)
    {
        AskNation("");
        return;
    }
    SetLoginStep(LoginStep::CharacterList);
    if (m_flow.settings.protocol.IsKo1298())
    {
        // 1298'de WIZ_LOADING_LOGIN gönderilmez; doğrudan boş WIZ_ALLCHAR_INFO_REQ gönderilir
        SendGame(MakeAllCharInfoRequestPacket1298());
        ArmLoginTimer(std::chrono::seconds(10));
        return;
    }
    if (!m_flow.loadingSent)
    {
        m_flow.loadingSent = true;
        SendGame(MakeLoadingLoginPacket());
        ArmLoginTimer(std::chrono::milliseconds(150), FlowWait::LoadingDelay);
        return;
    }
    SendGame(MakeAllCharInfoRequestPacket());
    ArmLoginTimer(std::chrono::seconds(10));
}

void PlayerCharacter::EnterGame()
{
    m_loginTimer.cancel();
    if (!MarkInGame())
    {
        FailLogin(std::format("Oyuna giriş aşaması geçersiz ({})", ToString(GetStage())));
        return;
    }
    SetLoginStep(LoginStep::InGame);
    if (m_flow.settings.relog)
    {
        // Kopmada aynı yere dönülsün: seçilmiş sunucu / kanal / karakter ayarlara yazılır, şifre yerine token saklanır
        m_relog.settings = m_flow.settings;
        if (m_relog.settings.serverName.empty())
            m_relog.settings.serverName = m_flow.chosenServer;
        if (m_relog.settings.channelName.empty())
            m_relog.settings.channelName = m_flow.chosenChannel;
        if (m_relog.settings.characterName.empty())
            m_relog.settings.characterName = m_flow.character.displayName;
        m_relog.token = m_flow.passwordToken;
        m_relog.armed = true;
        m_relog.running = false;
        m_relog.attempts = 0;
    }
    m_flow.passwordToken.clear();
    LOG_INFO("[{}] OYUNA GİRİŞ: seçim sonrası sunucu verisi alındı ({})", GetName(), m_flow.character.displayName);
    UpdateInfo([](CharacterInfo& info) {
        info.gameStartedAt = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    });
    SetStatus("Oyunda", "ok");
    StartHeartbeat();
    StartGameTick();
}

// ------------------------------------------------------------------------------------------------
// Zamanlayıcılar
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::ArmLoginTimer(std::chrono::milliseconds timeout, FlowWait wait)
{
    m_flowWait = wait;
    const uint64 generation = m_flowGeneration;
    const LoginStep step = m_loginStep;
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    m_loginTimer.expires_after(timeout);
    m_loginTimer.async_wait([weak, generation, step](const asio::error_code& ec) {
        if (ec)
            return;
        auto self = weak.lock();
        if (!self)
            return;
        ThreadPool::BusyScope busy(self->GetName());
        auto* player = static_cast<PlayerCharacter*>(self.get());
        // Akış yeniden başladıysa veya adım ilerlediyse eski zamanlayıcı yok sayılır.
        if (player->m_flowGeneration == generation && player->m_loginStep == step)
            player->OnLoginTimeout();
    });
}

void PlayerCharacter::OnLoginTimeout()
{
    const LoginStep step = m_loginStep;
    switch (m_flowWait)
    {
    case FlowWait::ScanWait:
        ContinueToLobby();
        return;
    case FlowWait::LoginDrain:
        // WIZ_LOGIN sonrası toplanan paketlerde captcha yoksa karakter listesi istenir.
        if (m_captcha.active)
            SetLoginStep(LoginStep::Captcha);
        else
            RequestCharacterList();
        return;
    case FlowWait::LoadingDelay:
        SendGame(MakeAllCharInfoRequestPacket());
        ArmLoginTimer(std::chrono::seconds(10));
        return;
    case FlowWait::GameStart1:
        LOG_INFO("[{}] WIZ_GAMESTART (1) sonrası {} paket", GetName(), m_flow.packetsAfterGameStart);
        if (m_flow.settings.protocol.IsKo1298())
        {
            SendGame(MakeGameStartPacket1298(2));
            EnterGame();
            return;
        }
        SendGame(MakeGameStartPacket(2, m_flow.settings.tradeState, m_flow.character.name));
        SendGame(MakeHotkeyRequestPacket());
        ArmLoginTimer(std::chrono::seconds(4), FlowWait::GameStart2);
        return;
    case FlowWait::GameStart2:
        LOG_INFO("[{}] WIZ_GAMESTART (2) sonrası toplam {} paket", GetName(), m_flow.packetsAfterGameStart);
        if (m_flow.packetsAfterGameStart > 0)
            EnterGame();
        else
            FailLogin("Karakter seçimi sonrası sunucudan veri gelmedi");
        return;
    case FlowWait::CreationReply:
        // Sunucu yanıt vermedi: tekrar denemeden önce liste yenilenir (ManagerApp TickCreationState)
        m_creation.pending = false;
        m_creation.pendingOpcode = 0;
        CreationResult(step == LoginStep::NationSelect ? "nation" : "create", 257, false,
            "Sunucu yanıt vermedi; tekrar denemeden önce liste yenilendi");
        if (step == LoginStep::NationSelect)
            AskNation("");
        else
            RequestCharacterList();
        return;
    case FlowWait::Timeout:
        break;
    }

    if ((step == LoginStep::LobbyHandshake || (step == LoginStep::ServerList && m_flow.settings.protocol.IsKo1298())) && m_flow.scanning)
    {
        NextLobbyPort("yanıt yok");
        return;
    }
    if (step == LoginStep::ServerSelect || step == LoginStep::CharacterChoose || step == LoginStep::NationSelect)
    {
        FailLogin("Seçim 5 dakika içinde yapılmadı", true);
        return;
    }
    FailLogin(std::format("Zaman aşımı ({})", ToString(step)));
}

void PlayerCharacter::StartHeartbeat()
{
    m_flow.lastLongHeartbeat = std::chrono::steady_clock::now();
    if (m_flow.settings.protocol.IsKo1298())
        SendGame(MakeSpeedHackCheckPacket1298(true, static_cast<float>(SecondsSinceStart())));
    else
        SendGame(MakeSpeedHackCheckPacket(0, SecondsSinceStart())); // girişte bir kez
    ScheduleHeartbeat();
}

void PlayerCharacter::ScheduleHeartbeat()
{
    const uint64 generation = m_flowGeneration;
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    m_heartbeatTimer.expires_after(m_flow.settings.heartbeat);
    m_heartbeatTimer.async_wait([weak, generation](const asio::error_code& ec) {
        if (ec)
            return;
        auto self = weak.lock();
        if (!self)
            return;
        ThreadPool::BusyScope busy(self->GetName());
        auto* player = static_cast<PlayerCharacter*>(self.get());
        if (player->m_flowGeneration != generation || player->m_loginStep != LoginStep::InGame)
            return;

        if (player->m_flow.settings.protocol.IsKo1298())
        {
            player->SendGame(MakeSpeedHackCheckPacket1298(false, static_cast<float>(SecondsSinceStart())));
            player->ScheduleHeartbeat();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        uint8 kind = 0;
        if (now - player->m_flow.lastLongHeartbeat >= player->m_flow.settings.heartbeatLong)
        {
            kind = 1;
            player->m_flow.lastLongHeartbeat = now;
        }
        player->SendGame(MakeSpeedHackCheckPacket(kind, SecondsSinceStart()));
        player->ScheduleHeartbeat();
    });
}

// ------------------------------------------------------------------------------------------------
// Durum
// ------------------------------------------------------------------------------------------------

bool PlayerCharacter::IsLoginFlowActive() const
{
    const LoginStep step = m_loginStep;
    return step != LoginStep::Idle && step != LoginStep::Failed && step != LoginStep::InGame;
}

void PlayerCharacter::SetLoginStep(LoginStep step)
{
    LoginStep previous = m_loginStep.exchange(step);
    if (previous != step)
        LOG_DEBUG("[{}] Giriş adımı: {} -> {}", GetName(), ToString(previous), ToString(step));
}

// İstemci gibi: oyun sunucusu tarafında giriş tamamlanamazsa (WIZ_LOGIN reddi, bağlantı kopması, zaman aşımı...)
// sunucu listesine dönülür ve alınmış liste yeniden gösterilir; kayıtlı sunucuya otomatik tekrar bağlanılmaz.
// Lobi onayı alındığından lobi kapanmış olsa da seçim sürer.
void PlayerCharacter::ReturnToServerSelect(const std::string& reason)
{
    if (m_flow.servers.empty())
    {
        FailLogin(reason);
        return;
    }
    if (reason.empty())
        LOG_INFO("[{}] Geri: sunucu seçimine dönülüyor", GetName());
    else
        LOG_WARN("[{}] {}; sunucu seçimine dönülüyor", GetName(), reason);
    m_loginTimer.cancel();
    m_heartbeatTimer.cancel();
    StopGameTick();
    ResetCaptcha();
    m_loginAccepted = false;
    m_creation = {};
    // Oyun bağlantısına ait akış durumu: yeni bağlantıda WIZ_LOADING_LOGIN yeniden gönderilir
    m_flow.loadingSent = false;
    m_flow.characters.clear();
    m_flow.character = {};
    m_flow.packetsAfterGameStart = 0;
    // Önce aşama geri alınır: Game bağlantısının kapanması lobiyi kapatmasın ve girişi başarısız saymasın
    if (!TransitionStage(PlayerStage::GameConnected, PlayerStage::LoginAuthorized))
        SetStage(PlayerStage::LoginAuthorized);
    SetLoginStep(LoginStep::ServerSelect);
    CloseSocket(GameSlot);
    m_flow.askServer = true;
    SelectServer(reason);
    if (!reason.empty())
    {
        // Web bir kez popup gösterir; id her dönüşte değişir
        const auto id = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::lock_guard lock(m_errorMutex);
        m_choices["alert"] = {{"id", id}, {"message", reason}};
    }
}

void PlayerCharacter::FailLogin(const std::string& reason, bool final)
{
    // Yeniden giriş sırasında başarısızlık: sunucu listesinde beklemek yerine bir sonraki deneme planlanır
    if (m_relog.running && !final)
    {
        StopLoginFlow();
        CloseAllSockets();
        SetStage(PlayerStage::Offline);
        ScheduleRelog(reason.c_str());
        return;
    }
    // Oyun sunucusu aşamasındaki hata girişi bitirmez: sunucu listesine dönülür
    const LoginStep current = m_loginStep;
    if (!final && current >= LoginStep::GameConnect && current < LoginStep::InGame && !m_flow.servers.empty())
    {
        ReturnToServerSelect(reason);
        return;
    }
    if (final)
    {
        m_relog.armed = false;
        m_relog.running = false;
        m_relogTimer.cancel();
    }
    LOG_ERROR("[{}] Giriş başarısız ({}): {}", GetName(), ToString(GetLoginStep()), reason);
    if (m_loginStep != LoginStep::Failed)
        m_failedStep = m_loginStep.load();
    ++m_flowGeneration;
    m_loginTimer.cancel();
    m_heartbeatTimer.cancel();
    m_flow.passwordToken.clear();
    ReleaseLobbyScan();
    StopX3();
    ResetCaptcha();
    {
        std::lock_guard lock(m_errorMutex);
        m_loginError = reason;
        m_choices = nlohmann::json::object();
    }
    SetLoginStep(LoginStep::Failed);
    SetStatus(reason, "error");
    CloseAllSockets();
    SetStage(PlayerStage::Offline);
}

void PlayerCharacter::StopLoginFlow()
{
    ++m_flowGeneration;
    m_loginTimer.cancel();
    m_heartbeatTimer.cancel();
    StopGameTick();
    m_world = {};
    {
        const uint32 autoTransform = m_progress.autoTransform; // seçim yeniden girişte de sürer
        m_progress = {};
        m_progress.autoTransform = autoTransform;
    }
    PublishWorld();
    m_flow.passwordToken.clear();
    ReleaseLobbyScan();
    StopX3();
    ResetCaptcha();
    ClearChoices();
    if (m_loginStep != LoginStep::Failed)
        SetLoginStep(LoginStep::Idle);
}

void PlayerCharacter::SetStatus(const std::string& text, const char* level)
{
    UpdateInfo([&](CharacterInfo& info) {
        info.status = text;
        info.statusLevel = level;
    });
}

void PlayerCharacter::ScheduleRelog(const char* reason)
{
    if (!m_relog.armed || m_relog.attempts >= 5)
    {
        if (m_relog.armed)
        {
            SetStatus("Yeniden giriş 5 denemede başarısız", "err");
            m_relog = {};
        }
        return;
    }
    const int delay = std::max(5, m_relog.settings.relogDelaySeconds) * (m_relog.attempts + 1);
    ++m_relog.attempts;
    m_relog.running = true;
    LOG_WARN("[{}] {}; {} sn sonra yeniden giriş ({}. deneme)", GetName(), reason, delay, m_relog.attempts);
    SetStatus(std::format("Yeniden girişe {} sn", delay), "warn");
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    m_relogTimer.expires_after(std::chrono::seconds(delay));
    m_relogTimer.async_wait([weak](const asio::error_code& ec) {
        if (ec)
            return;
        auto self = weak.lock();
        if (!self)
            return;
        auto* player = static_cast<PlayerCharacter*>(self.get());
        if (!player->m_relog.armed || player->GetStage() != PlayerStage::Offline)
            return;
        player->SetLoginStep(LoginStep::LobbyConnect);
        player->BeginLogin(player->m_relog.settings, player->m_relog.token);
    });
}

bool PlayerCharacter::SubmitOtp(const std::string& code, std::string* error)
{
    if (code.size() != 6 || !std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; }))
    {
        if (error)
            *error = "OTP kodu 6 rakam olmalı";
        return false;
    }
    const std::string result = RunOnStrand([this, code]() -> std::string {
        if (m_loginStep != LoginStep::Otp)
            return std::format("OTP beklenmiyor (adım: {})", ToString(GetLoginStep()));
        SendLogin(MakeOtpPacket(m_flow.settings.account, m_flow.passwordToken, code));
        ArmLoginTimer(std::chrono::seconds(15));
        return {};
    });
    if (!result.empty() && error)
        *error = result;
    return result.empty();
}

bool PlayerCharacter::Relog(std::string* error)
{
    const std::string result = RunOnStrand([this]() -> std::string {
        if (!m_relog.armed)
            return "Yeniden giriş bilgisi yok (karakter oyunda değil ya da relog kapalı)";
        StopLoginFlow();
        CloseAllSockets();
        SetStage(PlayerStage::Offline);
        UpdateInfo([](CharacterInfo& info) { info.gameStartedAt = 0; });
        m_relog.attempts = 0;
        ScheduleRelog("kullanıcı relog istedi");
        return {};
    });
    if (!result.empty() && error)
        *error = result;
    return result.empty();
}

void PlayerCharacter::KickOnlineSession1298(const std::string& host, uint16 port)
{
    m_flow.kickRetried = true;
    const uint64 generation = m_flowGeneration;
    const std::string account = m_flow.settings.account;
    const ProxyConfig proxy = m_flow.settings.proxy;

    LOG_INFO("[{}] 1298: Hesap oyunda ({}:{}), WIZ_KICKOUT gönderiliyor", GetName(), host, port);
    SetStatus("Eski oturum düşürülüyor", "warn");

    CodecOptions opt;
    opt.handshakeMode = CodecHandshakeMode::None;
    auto conn = std::make_shared<TcpConnection>(GetStrand(), std::make_unique<GamePacketCodec>(std::move(opt)));
    auto timer = std::make_shared<asio::steady_timer>(GetStrand());
    std::weak_ptr<SocketHolder> weak = weak_from_this();

    auto retryAuth = [weak, generation, timer]() {
        timer->expires_after(std::chrono::milliseconds(1000));
        timer->async_wait([weak, generation, timer](const asio::error_code& ec) {
            if (ec)
                return;
            auto self = weak.lock();
            if (!self)
                return;
            auto* p = static_cast<PlayerCharacter*>(self.get());
            if (p->m_flowGeneration != generation || p->m_loginStep != LoginStep::LobbyAuth)
                return;
            if (!p->GetSocketInfo(LoginSlot).connected)
            {
                p->FailLogin("Lobi bağlantısı eski oturum düşürülürken kapandı");
                return;
            }
            p->SendLogin(MakeWorldLoginPacket1298(p->m_flow.settings.account, p->m_flow.passwordToken));
            p->ArmLoginTimer(std::chrono::seconds(10));
        });
    };

    TcpConnection::Handlers h;
    h.onConnected = [conn, account, timer, retryAuth]() {
        conn->Send(MakeKickoutPacket1298(account));
        timer->expires_after(std::chrono::milliseconds(300));
        timer->async_wait([conn, retryAuth](const asio::error_code&) {
            conn->Close();
            retryAuth();
        });
    };
    h.onConnectFailed = [weak, generation](const asio::error_code& ec) {
        if (auto self = weak.lock())
        {
            auto* p = static_cast<PlayerCharacter*>(self.get());
            if (p->m_flowGeneration == generation && p->m_loginStep == LoginStep::LobbyAuth)
                p->FailLogin("Eski oturumu düşürmek için bağlanılamadı: " + SystemErrorText(ec));
        }
    };
    conn->SetHandlers(std::move(h));
    conn->Connect(host, port, std::chrono::seconds(3), proxy, m_flow.settings.protocol.transport);
}
