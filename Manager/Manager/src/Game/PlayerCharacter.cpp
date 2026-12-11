#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Core/SystemErrorText.h"
#include "Net/GamePacketCodec.h"

using nlohmann::json;

const char* ToString(PlayerStage stage)
{
    switch (stage)
    {
    case PlayerStage::Offline:         return "Offline";
    case PlayerStage::LoginConnecting: return "LoginConnecting";
    case PlayerStage::LoginConnected:  return "LoginConnected";
    case PlayerStage::LoginAuthorized: return "LoginAuthorized";
    case PlayerStage::GameConnecting:  return "GameConnecting";
    case PlayerStage::GameConnected:   return "GameConnected";
    case PlayerStage::InGame:          return "InGame";
    }
    return "Unknown";
}

const char* ToString(LoginStep step)
{
    switch (step)
    {
    case LoginStep::Idle:            return "Idle";
    case LoginStep::X3Approval:      return "X3Approval";
    case LoginStep::LobbyConnect:    return "LobbyConnect";
    case LoginStep::LobbyHandshake:  return "LobbyHandshake";
    case LoginStep::LobbyAuth:       return "LobbyAuth";
    case LoginStep::Otp:             return "Otp";
    case LoginStep::ServerList:      return "ServerList";
    case LoginStep::ServerSelect:    return "ServerSelect";
    case LoginStep::GameConnect:     return "GameConnect";
    case LoginStep::GameHandshake:   return "GameHandshake";
    case LoginStep::GameLogin:       return "GameLogin";
    case LoginStep::Captcha:         return "Captcha";
    case LoginStep::NationSelect:    return "NationSelect";
    case LoginStep::CharacterList:   return "CharacterList";
    case LoginStep::CharacterChoose: return "CharacterChoose";
    case LoginStep::CharacterSelect: return "CharacterSelect";
    case LoginStep::GameStart:       return "GameStart";
    case LoginStep::InGame:          return "InGame";
    case LoginStep::Failed:          return "Failed";
    }
    return "Unknown";
}

PlayerCharacter::PlayerCharacter(asio::io_context& io, std::string name)
    : SocketHolder(io, std::move(name))
    , m_loginTimer(GetStrand())
    , m_heartbeatTimer(GetStrand())
    , m_captchaTimer(GetStrand())
    , m_relogTimer(GetStrand())
    , m_gameTimer(GetStrand())
{
    RegisterGameHandlers();
}

PlayerCharacter::~PlayerCharacter() = default;

bool PlayerCharacter::ConnectLogin(const std::string& host, uint16_t port, const ProxyConfig& proxy, std::string* error)
{
    if (!TransitionStage(PlayerStage::Offline, PlayerStage::LoginConnecting))
    {
        if (error)
            *error = std::format("Oyuncu zaten aktif (aşama: {}). Önce bağlantıyı kesin.", ToString(GetStage()));
        return false;
    }

    LOG_INFO("[{}] Login sunucusuna bağlanılıyor {}:{}{}", GetName(), host, port, proxy.Enabled() ? " (proxy " + proxy.ToString() + ")" : "");
    OpenSocket(LoginSlot, host, port, proxy);
    return true;
}

bool PlayerCharacter::MarkLoginAuthorized()
{
    if (!TransitionStage(PlayerStage::LoginConnected, PlayerStage::LoginAuthorized))
    {
        LOG_WARN("[{}] Login onayı verilemedi, mevcut aşama: {}", GetName(), ToString(GetStage()));
        return false;
    }
    return true;
}

bool PlayerCharacter::ConnectGame(const std::string& host, uint16_t port, const ProxyConfig& proxy, std::string* error)
{
    if (!TransitionStage(PlayerStage::LoginAuthorized, PlayerStage::GameConnecting))
    {
        if (error)
            *error = std::format("Login aşaması tamamlanmadan Game bağlantısı yapılamaz (aşama: {})", ToString(GetStage()));
        return false;
    }

    LOG_INFO("[{}] Game sunucusuna bağlanılıyor {}:{}{}", GetName(), host, port, proxy.Enabled() ? " (proxy " + proxy.ToString() + ")" : "");
    OpenSocket(GameSlot, host, port, proxy, std::nullopt, m_flow.settings.protocol.transport);
    return true;
}

bool PlayerCharacter::MarkInGame()
{
    return TransitionStage(PlayerStage::GameConnected, PlayerStage::InGame);
}

void PlayerCharacter::Disconnect()
{
    // Akış durumu yalnızca strand'de değişir; bu çağrı herhangi bir thread'den gelebilir.
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::dispatch(GetStrand(), [weak] {
        if (auto self = weak.lock())
        {
            auto* player = static_cast<PlayerCharacter*>(self.get());
            // Kullanıcının kestiği bağlantıda yeniden giriş yapılmaz
            player->m_relog = {};
            player->m_relogTimer.cancel();
            player->StopLoginFlow();
        }
    });
    CloseAllSockets();
    SetStage(PlayerStage::Offline);
}

bool PlayerCharacter::IsLoginAuthorized() const
{
    return m_stage >= PlayerStage::LoginAuthorized;
}

void PlayerCharacter::SetStageListener(StageListener listener)
{
    std::lock_guard lock(m_listenerMutex);
    m_stageListener = std::move(listener);
}

nlohmann::json PlayerCharacter::ToJson() const
{
    auto socketJson = [](const SocketInfo& info) {
        return nlohmann::json{
            {"connected", info.connected},
            {"host", info.host},
            {"port", info.port},
            {"proxy", info.proxy},
            {"bytesSent", info.bytesSent},
            {"bytesReceived", info.bytesReceived},
            {"packetsSent", info.packetsSent},
            {"packetsReceived", info.packetsReceived},
        };
    };

    json info;
    {
        std::lock_guard lock(m_infoMutex);
        info = m_info.SummaryJson();
    }
    std::string loginError;
    json choices;
    json captcha;
    json world;
    {
        std::lock_guard lock(m_errorMutex);
        loginError = m_loginError;
        choices = m_choices;
        captcha = m_captchaJson;
        world = m_worldSummary;
    }

    return {
        {"name", GetName()},
        {"stage", ToString(GetStage())},
        {"loginStep", ToString(GetLoginStep())},
        {"loginError", loginError},
        {"failedStep", ToString(m_failedStep.load())},
        {"x3Approved", m_x3Approved.load()},
        {"choices", choices.is_null() ? json::object() : choices},
        {"captcha", captcha.is_null() ? json::object() : captcha},
        {"login", socketJson(GetSocketInfo(LoginSlot))},
        {"game", socketJson(GetSocketInfo(GameSlot))},
        {"info", std::move(info)},
        {"world", world.is_null() ? json::object() : std::move(world)},
    };
}

nlohmann::json PlayerCharacter::DetailsJson() const
{
    nlohmann::json j = ToJson();
    std::lock_guard lock(m_infoMutex);
    j["info"] = m_info.DetailsJson();
    return j;
}

void PlayerCharacter::UpdateInfo(const std::function<void(CharacterInfo&)>& update)
{
    std::lock_guard lock(m_infoMutex);
    update(m_info);
}

CharacterInfo PlayerCharacter::GetInfo() const
{
    std::lock_guard lock(m_infoMutex);
    return m_info;
}

// ------------------------------------------------------------------------------------------------
// Yönlendirme noktaları
// ------------------------------------------------------------------------------------------------

std::unique_ptr<IPacketFramer> PlayerCharacter::CreateFramer(SlotId slot)
{
    const auto& proto = m_flow.settings.protocol;
    CodecOptions opt;
    opt.compressHeaderSize = proto.compressHeader;
    opt.unpackBatch0x44 = proto.IsKo1298();
    if (proto.privateKey.size() == 8)
        opt.legacyPrivateKey = proto.privateKey;
    if (slot == LoginSlot)
    {
        opt.handshakeMode = proto.lobbyCrypto == LobbyCryptoMode::AesF2
            ? CodecHandshakeMode::Aes
            : CodecHandshakeMode::None;
    }
    else
    {
        switch (proto.gameCrypto)
        {
        case GameCryptoMode::Aes2B:      opt.handshakeMode = CodecHandshakeMode::Aes; break;
        case GameCryptoMode::JvCryption: opt.handshakeMode = CodecHandshakeMode::JvCryption; break;
        case GameCryptoMode::None:       opt.handshakeMode = CodecHandshakeMode::None; break;
        }
        if (proto.publicKey.size() == 8)
            opt.staticPublicKey = proto.publicKey;
    }
    return std::make_unique<GamePacketCodec>(std::move(opt));
}

void PlayerCharacter::OnLoginConnected()
{
    if (m_loginStep != LoginStep::LobbyConnect)
        return; // elle bağlantı: paketleri siz gönderirsiniz

    const auto& s = m_flow.settings;
    if (s.protocol.lobbyCrypto == LobbyCryptoMode::AesF2)
    {
        SetLoginStep(LoginStep::LobbyHandshake);
        SendLogin(Packet(OP_KEY_REQ));
        // Taramada her port kısa sürede yanıt vermeli.
        ArmLoginTimer(m_flow.scanning ? std::chrono::milliseconds(2400) : std::chrono::milliseconds(10000));
        return;
    }

    if (s.protocol.IsKo1298())
    {
        // 1298/1299: şifresiz lobi; bağlanınca önce LS_SERVERLIST (0xF5) istenir
        SetLoginStep(LoginStep::ServerList);
        SendLogin(MakeServerListRequestPacket1298());
        ArmLoginTimer(m_flow.scanning ? std::chrono::milliseconds(2400) : std::chrono::milliseconds(10000));
        return;
    }

    // Şifresiz lobi (USKO paket düzeni)
    SetLoginStep(LoginStep::LobbyAuth);
    SendLogin(MakeWorldLoginPacket(s.account, m_flow.passwordToken, m_flow.otpAuth));
    ArmLoginTimer(std::chrono::seconds(10));
}

void PlayerCharacter::OnGameConnected()
{
    if (m_loginStep != LoginStep::GameConnect)
        return;

    SetLoginStep(LoginStep::GameHandshake);
    if (m_flow.settings.protocol.IsKo1298())
        SendGame(MakeVersionCheckPacket1298());
    else
        SendGame(MakeVersionCheckPacket());
    ArmLoginTimer(std::chrono::seconds(10));
}

void PlayerCharacter::HandleLoginPacket(Packet& packet)
{
    if (!DispatchLobby(packet))
        RecvUnhandled(LoginSlot, packet);
}

void PlayerCharacter::HandleGamePacket(Packet& packet)
{
    bool handled;
    if (GetStage() == PlayerStage::InGame)
        handled = DispatchPreLogin(packet) || DispatchInGame(packet);
    else
        handled = DispatchPreLogin(packet) || DispatchCharacterSelect(packet) || DispatchLoading(packet);

    if (m_loginStep == LoginStep::GameStart)
        ++m_flow.packetsAfterGameStart;
    if (!handled)
        RecvUnhandled(GameSlot, packet); // hiçbir switch'te case'i olmayan opcode'lar
}

// ------------------------------------------------------------------------------------------------
// SocketHolder callback'leri (holder strand'i üzerinde)
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::OnSocketConnected(SlotId slot)
{
    if (slot == LoginSlot)
    {
        if (TransitionStage(PlayerStage::LoginConnecting, PlayerStage::LoginConnected))
            OnLoginConnected();
    }
    else if (slot == GameSlot)
    {
        if (TransitionStage(PlayerStage::GameConnecting, PlayerStage::GameConnected))
            OnGameConnected();
    }
}

void PlayerCharacter::OnSocketConnectFailed(SlotId slot, const asio::error_code& ec)
{
    if (slot == LoginSlot)
    {
        if (m_loginStep == LoginStep::LobbyConnect && m_flow.scanning)
        {
            LOG_DEBUG("[{}] Lobi portu {} kapalı: {}", GetName(), m_flow.lobbyPort, SystemErrorText(ec));
            NextLobbyPort("bağlantı yok");
            return;
        }
        LOG_WARN("[{}] Login sunucusuna bağlanılamadı: {}", GetName(), SystemErrorText(ec));
        TransitionStage(PlayerStage::LoginConnecting, PlayerStage::Offline);
        if (m_loginStep == LoginStep::LobbyConnect)
            FailLogin("Login sunucusuna bağlanılamadı: " + SystemErrorText(ec));
    }
    else if (slot == GameSlot)
    {
        // Login onayı geçerliliğini korur; Game bağlantısı tekrar denenebilir.
        LOG_WARN("[{}] Game sunucusuna bağlanılamadı: {}", GetName(), SystemErrorText(ec));
        TransitionStage(PlayerStage::GameConnecting, PlayerStage::LoginAuthorized);
        if (m_loginStep == LoginStep::GameConnect)
            FailLogin("Game sunucusuna bağlanılamadı: " + SystemErrorText(ec));
    }
}

void PlayerCharacter::OnSocketPacket(SlotId slot, Packet& packet)
{
    try
    {
        if (slot == LoginSlot)
            HandleLoginPacket(packet);
        else if (slot == GameSlot)
            HandleGamePacket(packet);

        // ByteBuffer taşan okumada hata vermez, 0 döner; işleyicideki uyumsuz okumayı görünür kılar.
        if (packet.ReadOverflow())
            LOG_WARN("[{}] Paket verisinin sonundan fazlası okundu (slot {}, opcode 0x{:02X}, {} byte): {}",
                GetName(), slot, packet.GetOpcode(), packet.WireSize(), packet.ToHex());
    }
    catch (const std::exception& ex)
    {
        LOG_ERROR("[{}] Paket işlenirken hata (slot {}, opcode 0x{:02X}): {}", GetName(), slot, packet.GetOpcode(), ex.what());
        // Giriş sırasında okunamayan paket akışı kilitler; beklemek yerine durdur.
        if (IsLoginFlowActive())
            FailLogin(std::format("Paket 0x{:02X} okunamadı: {}", packet.GetOpcode(), ex.what()));
    }
}

void PlayerCharacter::OnSocketDisconnected(SlotId slot, const asio::error_code& ec)
{
    if (slot == LoginSlot)
    {
        LOG_INFO("[{}] Login bağlantısı kapandı: {}", GetName(), SystemErrorText(ec));
        // Onay alınmadan kopma -> başa dön. Onay alındıysa (Login sunucusunun kapatması normaldir) aşama korunur.
        TransitionStage(PlayerStage::LoginConnected, PlayerStage::Offline);

        const LoginStep step = m_loginStep;
        if ((step == LoginStep::LobbyHandshake || (step == LoginStep::ServerList && m_flow.settings.protocol.IsKo1298())) && m_flow.scanning)
            NextLobbyPort("bağlantı kapandı");
        // Oyun girişi reddedilip listeye dönüldüyse lobi onayı zaten alınmıştır; lobinin kapanması seçimi bozmaz
        else if (step >= LoginStep::LobbyConnect && step <= LoginStep::ServerSelect && !m_flow.askServer)
            FailLogin("Lobi bağlantısı giriş tamamlanmadan kapandı");
    }
    else if (slot == GameSlot)
    {
        LOG_INFO("[{}] Game bağlantısı kapandı: {}", GetName(), SystemErrorText(ec));
        const LoginStep step = m_loginStep;
        // Giriş tamamlanmadan kopma: lobiyi kapatmadan sunucu listesine dönülür (FailLogin yönlendirir)
        if (step >= LoginStep::GameConnect && step < LoginStep::InGame && !m_flow.servers.empty())
        {
            FailLogin("Oyun bağlantısı giriş tamamlanmadan kapandı");
            return;
        }
        PlayerStage stage = GetStage();
        if (stage == PlayerStage::GameConnected || stage == PlayerStage::InGame)
        {
            CloseAllSockets();
            SetStage(PlayerStage::Offline);
        }

        if (step == LoginStep::InGame)
        {
            StopLoginFlow();
            SetStatus("Oyun bağlantısı koptu", "warn");
            UpdateInfo([](CharacterInfo& info) { info.gameStartedAt = 0; });
            ScheduleRelog("oyun bağlantısı koptu");
        }
        else if (step >= LoginStep::GameConnect && step < LoginStep::InGame)
        {
            FailLogin("Oyun bağlantısı giriş tamamlanmadan kapandı");
        }
    }
}

// ------------------------------------------------------------------------------------------------

void PlayerCharacter::SetStage(PlayerStage stage)
{
    PlayerStage previous = m_stage.exchange(stage);
    if (previous != stage)
        NotifyStage(previous, stage);
}

bool PlayerCharacter::TransitionStage(PlayerStage from, PlayerStage to)
{
    if (!m_stage.compare_exchange_strong(from, to))
        return false;
    if (from != to)
        NotifyStage(from, to);
    return true;
}

void PlayerCharacter::NotifyStage(PlayerStage oldStage, PlayerStage newStage)
{
    LOG_INFO("[{}] Aşama: {} -> {}", GetName(), ToString(oldStage), ToString(newStage));

    StageListener listener;
    {
        std::lock_guard lock(m_listenerMutex);
        listener = m_stageListener;
    }
    if (listener)
        listener(*this, oldStage, newStage);
}
