// ============================================================================
//  Gelen paket dağıtıcı (ManagerApp CharacterRecv'den aktarıldı). Sunucudaki CUser::HandlePacket yapısı:
//    1) aşamaya göre (lobi / giriş öncesi / karakter seçimi / yükleme / oyunda) bir switch
//    2) her case tek bir Recv* fonksiyonuna dallanır
//  Aşama kapıları HandleLoginPacket / HandleGamePacket içindedir (PlayerCharacter.cpp).
//  Otomatik giriş sürüyorsa Recv* fonksiyonları akışı bir sonraki adıma taşır; elle bağlantıda yalnızca loglar.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Data/GameData.h"

#include <algorithm>

// ---- Lobi (Login soketi) ----
bool PlayerCharacter::DispatchLobby(Packet& packet)
{
    switch (packet.GetOpcode())
    {
    case OP_KEY_REQ:
        RecvLobbyKey(packet);
        break;
    case OP_WORLD_LOGIN:
    case OP_WORLD_LOGIN_RESUME:
        RecvWorldLogin(packet);
        break;
    case OP_SERVER_LIST:
        RecvServerList(packet);
        break;
    case OP_OTP:
        RecvOtp(packet);
        break;
    case OP_NOTICE:
        RecvLobbyNotice(packet);
        break;
    default:
        return false;
    }
    return true;
}

// ---- Giriş öncesi: versiyon / login / captcha (her aşamada geçerli) ----
bool PlayerCharacter::DispatchPreLogin(Packet& packet)
{
    switch (packet.GetOpcode())
    {
    case WIZ_XIGNCODE:
        RecvXigncode(packet);
        break;
    case WIZ_VERSION_CHECK:
        RecvVersionCheck(packet);
        break;
    case WIZ_LOGIN:
        RecvLogin(packet);
        break;
    case WIZ_CAPTCHA:
        RecvCaptcha(packet);
        break;
    default:
        return false;
    }
    return true;
}

// ---- Karakter seçimi ----
bool PlayerCharacter::DispatchCharacterSelect(Packet& packet)
{
    switch (packet.GetOpcode())
    {
    case WIZ_LOADING_LOGIN:
        RecvLoadingLogin(packet);
        break;
    case WIZ_SEL_NATION:
        RecvSelectNation(packet);
        break;
    case WIZ_NEW_CHAR:
        RecvNewCharacter(packet);
        break;
    case WIZ_ALLCHAR_INFO_REQ:
        RecvAllCharInfo(packet);
        break;
    case WIZ_SEL_CHAR:
        RecvSelectCharacter(packet);
        break;
    default:
        return m_router.Route(packet); // durum / dünya paketleri
    }
    return true;
}

// ---- Karakter seçildi, dünya yükleniyor (sunucudaki "oyunda değil" switch'i) ----
bool PlayerCharacter::DispatchLoading(Packet& packet)
{
    switch (packet.GetOpcode())
    {
    case WIZ_GAMESTART:
        RecvGameStart(packet);
        break;
    default:
        return m_router.Route(packet);
    }
    return true;
}

// ---- Oyunda: opcode -> işleyici tablosu (PlayerCharacterWorld.cpp RegisterGameHandlers) ----
bool PlayerCharacter::DispatchInGame(Packet& packet)
{
    const bool handled = m_router.Route(packet);
    // Eski QuestCompletionRelevantPacket: envanter / Noah / seviye değişimi eşya görevlerinin tamamlanmasını değiştirebilir
    switch (packet.GetOpcode())
    {
    case WIZ_MYINFO: case WIZ_ITEM_MOVE: case WIZ_ITEM_REMOVE: case WIZ_ITEM_COUNT_CHANGE: case WIZ_ITEM_GET: case WIZ_ITEM_DROP:
    case WIZ_ITEM_TRADE: case WIZ_WAREHOUSE: case WIZ_GOLD_CHANGE: case WIZ_ITEM_REPAIR: case WIZ_EXCHANGE: case WIZ_MERCHANT:
    case WIZ_VIP_STORAGE: case WIZ_MINING: case WIZ_LEVEL_CHANGE:
        m_progress.completionDirty = true;
        break;
    default:
        break;
    }
    return handled;
}

// ------------------------------------------------------------------------------------------------
// Lobi
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvLobbyKey(Packet& packet)
{
    // Anahtarı codec zaten uyguladı: [keyLen u8][key]
    uint8 keyLength = packet.size() > 0 ? packet.contents()[0] : 0;
    LOG_DEBUG("[{}] Lobi anahtarı alındı ({}; keyLen={})", GetName(), keyLength ? "AES" : "açık", keyLength);

    if (m_loginStep != LoginStep::LobbyHandshake)
        return;

    const auto& s = m_flow.settings;
    if (m_flow.scanning)
    {
        // ManagerApp findLobbyPort: tarama bağlantısı kapatılır, sunucu listesi için yeni bağlantı açılır.
        LOG_INFO("[{}] Lobi portu: {} (anahtar yanıtı alındı)", GetName(), m_flow.lobbyPort);
        SetCachedLobbyPort(s.loginHost, m_flow.lobbyPort);
        m_flow.scanning = false;
        ReleaseLobbyScan();
        m_loginTimer.cancel();
        CloseLogin();
        ConnectLobby(m_flow.lobbyPort);
        return;
    }

    LOG_INFO("[{}] Lobi şifre durumu: {}; keyLen={}", GetName(), keyLength ? "AES" : "açık", keyLength);
    SetLoginStep(LoginStep::LobbyAuth);
    SendLogin(MakeWorldLoginPacket(s.account, m_flow.passwordToken, m_flow.otpAuth));
    ArmLoginTimer(std::chrono::seconds(10));
}

static std::string AuthError1298(uint8 status)
{
    switch (status)
    {
    case 2:  return "Hesap bulunamadı";
    case 3:  return "Şifre yanlış";
    case 4:  return "Hesap engelli (banlı)";
    case 5:  return "Hesap başka bir yerde açık";
    case 7:  return "Sunucu bakımda";
    case 8:  return "Çok fazla hatalı giriş denemesi";
    case 9:  return "IP adresi engelli";
    case 10: return "E-posta adresi doğrulanmamış";
    default: return std::format("Lobi girişi reddedildi (1298 durum {})", status);
    }
}

void PlayerCharacter::RecvWorldLogin(Packet& packet)
{
    const auto& s = m_flow.settings;
    if (s.protocol.IsKo1298())
    {
        LobbyAuthReply reply = ReadLobbyAuthReply1298(packet);
        LOG_DEBUG("[{}] 1298 lobi giriş yanıtı: durum {}", GetName(), reply.status);
        if (m_loginStep != LoginStep::LobbyAuth)
            return;

        if (reply.status == 1)
        {
            LOG_INFO("[{}] 1298 hesap doğrulandı", GetName());
            SendLogin(Packet(OP_NOTICE)); // LS_NEWS (0xF6)
            SelectServer();
            return;
        }
        if (reply.status == 5 && s.protocol.autoKickOnline && !m_flow.kickRetried && !reply.kickIp.empty() && reply.kickPort != 0)
        {
            KickOnlineSession1298(reply.kickIp, reply.kickPort);
            return;
        }
        // 2: hesap yok, 3: şifre yanlış, 4: banlı, 10: e-posta doğrulanmamış -> kalıcı hata (relog durur)
        const bool isFinal = (reply.status == 2 || reply.status == 3 || reply.status == 4 || reply.status == 10);
        FailLogin(AuthError1298(reply.status), isFinal);
        return;
    }

    LobbyAuthReply reply = ReadLobbyAuthReply(packet);
    LOG_DEBUG("[{}] Lobi giriş yanıtı: durum {}", GetName(), reply.status);
    if (m_loginStep != LoginStep::LobbyAuth)
        return;

    // Lobi oyun girişinde kullanılacak yenilenmiş PW-TOKEN gönderebilir.
    if (!reply.passwordToken.empty())
        m_flow.passwordToken = std::move(reply.passwordToken);

    switch (reply.status)
    {
    case 1:
        SetLoginStep(LoginStep::ServerList);
        SendLogin(MakeServerListRequestPacket());
        ArmLoginTimer(std::chrono::seconds(10));
        break;
    case 4:
        FailLogin("Hesap engelli (banlı)", true);
        break;
    case 5:
        FailLogin("Hesap başka bir yerde açık (önceki oturumu sonlandırma henüz desteklenmiyor)");
        break;
    case 0x10:
        if (!s.protocol.otpEnabled)
        {
            FailLogin("Sunucu 6 haneli OTP istedi ancak bu sunucu profilinde OTP modülü kapalı", true);
            break;
        }
        // Hesap OTP istiyor: kod Web'den (player.otp) beklenir, lobi bağlantısı açık kalır
        AskForChoice(LoginStep::Otp, {{"otp", true}}, "Hesap 6 haneli OTP kodu istiyor");
        break;
    default:
        FailLogin(std::format("Lobi girişi reddedildi (durum {})", reply.status));
        break;
    }
}

void PlayerCharacter::RecvOtp(Packet& packet)
{
    // [durum i16] 1: [onay uzunluğu u8][onay]; 2 yanlış, 3 kullanılmış, 4 saat uyumsuz
    if (m_loginStep != LoginStep::Otp || packet.size() < 2)
        return;
    const int16 status = packet.read<int16>(0);
    if (status == 1 && packet.size() >= 3)
    {
        const size_t length = packet.contents()[2];
        if (packet.size() != 3 + length)
        {
            FailLogin("OTP onayı geçersiz", true);
            return;
        }
        m_flow.otpAuth.assign(reinterpret_cast<const char*>(packet.contents() + 3), length);
        ClearChoices();
        LOG_INFO("[{}] OTP onaylandı", GetName());
        SetLoginStep(LoginStep::LobbyAuth);
        SendLogin(MakeWorldLoginPacket(m_flow.settings.account, m_flow.passwordToken, m_flow.otpAuth));
        ArmLoginTimer(std::chrono::seconds(10));
        return;
    }
    const char* text = status == 2 ? "OTP kodu yanlış" : status == 3 ? "OTP kodu daha önce kullanılmış"
        : status == 4 ? "OTP saati uyumsuz" : "OTP reddedildi";
    LOG_WARN("[{}] {} (durum {})", GetName(), text, status);
    AskForChoice(LoginStep::Otp, {{"otp", true}}, text); // yeni kod girilebilir
}

void PlayerCharacter::RecvServerList(Packet& packet)
{
    const auto& s = m_flow.settings;
    auto servers = s.protocol.IsKo1298() ? ParseServerList1298(packet) : ParseServerList(packet);
    LOG_INFO("[{}] {} sunucu:", GetName(), servers.size());
    for (size_t i = 0; i < servers.size(); ++i)
        LOG_INFO("[{}]   [{}] {} -> {} (CCU {})", GetName(), i, servers[i].nameRaw, servers[i].publicIp, servers[i].population);

    if (m_loginStep != LoginStep::ServerList)
        return;

    if (s.protocol.IsKo1298() && m_flow.scanning)
    {
        LOG_INFO("[{}] 1298 lobi portu bulundu: {}", GetName(), m_flow.lobbyPort);
        SetCachedLobbyPort(s.loginHost, m_flow.lobbyPort);
        m_flow.scanning = false;
        ReleaseLobbyScan();
    }

    m_flow.servers = std::move(servers);
    if (s.protocol.IsKo1298())
    {
        // 1298 akışı: F5 sunucu listesi alındı, şimdi F3 (LS_LOGIN_REQ) gönderilir
        SetLoginStep(LoginStep::LobbyAuth);
        SendLogin(MakeWorldLoginPacket1298(s.account, m_flow.passwordToken));
        ArmLoginTimer(std::chrono::seconds(10));
        return;
    }
    SelectServer();
}

void PlayerCharacter::RecvLobbyNotice(Packet& packet)
{
    std::string text(reinterpret_cast<const char*>(packet.contents()), std::min<size_t>(packet.size(), 120));
    LOG_DEBUG("[{}] Lobi duyurusu: {}", GetName(), Cp1254ToUtf8(text));
}

// ------------------------------------------------------------------------------------------------
// Oyun girişi
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvVersionCheck(Packet& packet)
{
    const auto& s = m_flow.settings;
    if (s.protocol.gameCrypto == GameCryptoMode::JvCryption || s.protocol.IsKo1298())
    {
        int16 version = 0;
        uint64 publicKey = 0;
        if (packet.size() >= 10)
            packet >> version >> publicKey;
        else if (packet.size() >= 2)
            packet >> version;
        LOG_INFO("[{}] Oyun sunucusu (1298/JvCryption) versiyon {} (publicKey=0x{:016X})", GetName(), version, publicKey);

        if (m_loginStep != LoginStep::GameHandshake)
            return;
        if (s.protocol.clientVersion != 0 && version != static_cast<int16>(s.protocol.clientVersion))
        {
            FailLogin(std::format("Sürüm uyumsuz: istemci {}, sunucu {}", s.protocol.clientVersion, version), true);
            return;
        }
        if (!X3SessionValid())
        {
            FailLogin("Aktif X3 oturumunun onaylı cihaz kimliği geçersiz; giriş gönderilmedi", true);
            return;
        }
        SetLoginStep(LoginStep::GameLogin);
        m_flow.loginSentAt = std::chrono::steady_clock::now();
        if (s.protocol.IsKo1298())
            SendGame(MakeGameLoginPacket1298(s.account, m_flow.passwordToken));
        else
            SendGame(MakeGameLoginPacket(s.account, m_flow.passwordToken, s.hwid, m_flow.otpAuth));
        ArmLoginTimer(std::chrono::seconds(10));
        return;
    }

    // Anahtarı codec zaten uyguladı: [mode u8][version i16][keyLen u8][key]
    uint8 mode = 0, keyLength = 0;
    int16 version = 0;
    packet >> mode >> version >> keyLength;
    LOG_INFO("[{}] Oyun sunucusu versiyon {} ({}; keyLen={})", GetName(), version, keyLength ? "AES" : "açık", keyLength);

    if (m_loginStep != LoginStep::GameHandshake)
        return;

    if (s.protocol.clientVersion != 0 && version != static_cast<int16>(s.protocol.clientVersion))
    {
        FailLogin(std::format("Sürüm uyumsuz: istemci {}, sunucu {}", s.protocol.clientVersion, version), true);
        return;
    }

    // X3 aktifse yalnızca bu oturumda onaylı HWID ile giriş yapılır.
    if (!X3SessionValid())
    {
        FailLogin("Aktif X3 oturumunun onaylı cihaz kimliği geçersiz; giriş gönderilmedi", true);
        return;
    }
    SetLoginStep(LoginStep::GameLogin);
    m_flow.loginSentAt = std::chrono::steady_clock::now();
    SendGame(MakeGameLoginPacket(s.account, m_flow.passwordToken, s.hwid, m_flow.otpAuth));
    ArmLoginTimer(std::chrono::seconds(10));
}

// WIZ_LOGIN ret kodları: istemcinin gösterdiği metin (Texts_us veya sabit)
static std::string LoginRejectText(uint8 result, Packet& packet)
{
    uint32 textId = 0;
    switch (result)
    {
        case 0x12: textId = 2947; break;
        case 0x14: textId = 6958; break;
        case 0x15: textId = 6956; break;
        case 0x16: textId = 6959; break;
        case 0x1E: textId = 16707; break;
        case 0x1F: textId = 16708; break;
        case 0x20: textId = 16709; break;
        default: break;
    }
    std::string text;
    if (textId)
    {
        text = GameData::Get().Text(textId);
        // Metindeki "\n" kaçışı satır sonuna çevrilir
        for (size_t pos; (pos = text.find("\\n")) != std::string::npos;)
            text.replace(pos, 2, "\n");
    }
    else if (result == 0x2B)
        text = "Access to this server is currently unavailable for your account.";
    else if (result == 0x2D)
    {
        // Paket devamı: açılış saat, dakika, kapanış saat, dakika
        uint8 h1 = 0, m1 = 0, h2 = 0, m2 = 0;
        packet >> h1 >> m1 >> h2 >> m2;
        text = std::format("This channel is currently not available...Available Time : {:02}:{:02} ~ {:02}:{:02} (server time)", h1, m1, h2, m2);
    }
    else if (result == 0x2E)
        text = "Server Entry Requirements are not met .. (Not Registered for pre-signup)";
    // Metni bilinen kodlarda yalnızca istemci metni gösterilir (kod logda kalır)
    return text.empty() ? std::format("Oyun girişi reddedildi (kod 0x{:02X})", result) : text;
}

static std::string GameLoginReject1298(uint8 reason)
{
    switch (reason)
    {
    case 1: return "Oyun sunucusu girişi reddetti";
    case 2: return "Çok fazla hatalı giriş denemesi";
    case 3: return "Sunucu bakımda";
    case 4: return "Önceki oturum kapatılıyor; birkaç saniye sonra tekrar deneyin";
    case 5: return "Giriş isteği zaten işleniyor";
    case 6: return "IP adresi engelli";
    default: return std::format("Oyun girişi reddedildi (1298 neden {})", reason);
    }
}

void PlayerCharacter::RecvLogin(Packet& packet)
{
    uint8 result = 0;
    packet >> result;
    LOG_INFO("[{}] Oyun girişi sonucu: 0x{:02X} (00=ulus yok, 01=Karus, 02=El Morad)", GetName(), result);

    if (m_loginStep != LoginStep::GameLogin && m_loginStep != LoginStep::Captcha)
        return;

    const auto& s = m_flow.settings;
    if (IsLoginNationResult(result))
    {
        // Sonuç baytı hesabın ulusudur (0: henüz seçilmemiş -> karakter listesinden önce ulus sorulur)
        // Şifre token'ı oyuna girilince silinir: giriş tamamlanmadan listeye dönülürse tekrar WIZ_LOGIN için gerekir
        m_loginAccepted = true;
        m_creation.nation = result;
        UpdateInfo([result](CharacterInfo& info) { info.nation = GameData::Get().NationName(result); });
        // Captcha kapalıysa (ör. 1298) doğrudan karakter listesine geç (2.5 sn bekleme gerekmez).
        if (!s.protocol.captchaEnabled)
        {
            RequestCharacterList();
            return;
        }
        // Captcha geldiyse karakter listesi captcha kabul edilince istenir (ManagerApp loginAndChars).
        if (m_captcha.active)
        {
            SetLoginStep(LoginStep::Captcha);
            m_loginTimer.cancel();
            return;
        }
        // ManagerApp: WIZ_LOGIN gönderildikten sonra 2.5 sn paket toplanır, sonra captcha / karakter listesine geçilir.
        const auto elapsed = std::chrono::steady_clock::now() - m_flow.loginSentAt;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::milliseconds(2500) - elapsed);
        ArmLoginTimer(std::max(remaining, std::chrono::milliseconds(0)), FlowWait::LoginDrain);
    }
    else if (s.protocol.IsKo1298() && result == 0xFF)
    {
        uint8 reason = 0;
        if (packet.remaining() >= 1)
            packet >> reason;
        ReturnToServerSelect(GameLoginReject1298(reason));
    }
    else
    {
        ReturnToServerSelect(LoginRejectText(result, packet));
    }
}

// WIZ_CAPTCHA: [01][alt kod][...]
//   görüntü: 01 | 01 veya 06 | bayrak!=0 | u32 uzunluk | TGA
//   sonuç:   01 | 02 veya 07 | 01 = kabul, diğer = ret
void PlayerCharacter::RecvCaptcha(Packet& packet)
{
    if (!m_flow.settings.protocol.captchaEnabled)
    {
        LOG_WARN("[{}] WIZ_CAPTCHA geldi ancak bu sunucu profilinde Captcha modülü kapalı", GetName());
        return;
    }
    if (packet.size() < 3 || packet.contents()[0] != 1)
        return;
    const uint8 sub = packet.contents()[1];
    const uint8 flag = packet.contents()[2];
    if ((sub == 1 || sub == 6) && flag != 0)
        OnCaptchaImage(packet, sub);
    else if ((sub == 2 || sub == 7) && sub == m_captcha.answerSub && m_captcha.phase == "awaiting-result")
    {
        if (packet.size() != 3)
        {
            LOG_WARN("[{}] Beklenmeyen captcha sonuç uzunluğu: {}", GetName(), packet.size());
            return;
        }
        OnCaptchaResult(flag == 1);
    }
}

// Oyun sunucusunun XIGNCODE isteği X3 köprüsüne iletilir; yanıt OnX3Response ile geri gönderilir.
void PlayerCharacter::RecvXigncode(Packet& packet)
{
    if (!m_flow.settings.protocol.x3Enabled)
    {
        LOG_DEBUG("[{}] WIZ_XIGNCODE yoksayıldı (X3 modülü kapalı)", GetName());
        return;
    }
    if (packet.size() < sizeof(uint16))
    {
        LOG_WARN("[{}] [Xigncode] geçersiz paket: buffer uzunluğu eksik", GetName());
        return;
    }
    const uint16 bufferSize = packet.read<uint16>(0);
    if (!bufferSize || bufferSize > 16384 || bufferSize > packet.size() - sizeof(uint16))
    {
        LOG_WARN("[{}] [Xigncode] geçersiz buffer: size={} paket={}", GetName(), bufferSize, packet.size());
        return;
    }

    Bytes buffer(packet.contents() + sizeof(uint16), packet.contents() + sizeof(uint16) + bufferSize);
    const uint32 requestId = SendXigncodeRequest(buffer);
    if (!requestId)
    {
        LOG_WARN("[{}] [Xigncode] X3 isteği kuyruğa alınamadı: size={}", GetName(), bufferSize);
        return;
    }
    LOG_DEBUG("[{}] [Xigncode] X3 isteği gönderildi: request={} size={}", GetName(), requestId, bufferSize);
}

uint32 PlayerCharacter::SendXigncodeRequest(const Bytes& input)
{
    const PlayerStage stage = GetStage();
    if ((stage != PlayerStage::GameConnected && stage != PlayerStage::InGame) || m_loginStep < LoginStep::GameLogin
        || !m_flow.gameGeneration || !X3SessionValid() || input.size() > 16384)
        return 0;
    const uint64 context = (m_flow.gameGeneration << 8) | uint64(WIZ_XIGNCODE);
    return m_x3->SendRequest(input.data(), static_cast<uint32>(input.size()), context);
}

void PlayerCharacter::OnX3Response(const X3Response& response)
{
    LOG_DEBUG("[{}] [X3] yanıt request={} session={} context={} inputSize={} responseSize={}", GetName(),
        response.requestId, response.sessionId, response.requestContext, response.input.size(), response.response.size());

    // Genel X3 yanıtları oyun paketine çevrilmez; bağlam yanıtı isteği gönderen oyun bağlantısına bağlar.
    if ((response.requestContext & 0xFF) != WIZ_XIGNCODE)
        return;
    const PlayerStage stage = GetStage();
    if (!m_flow.gameGeneration || response.requestContext != ((m_flow.gameGeneration << 8) | uint64(WIZ_XIGNCODE))
        || (stage != PlayerStage::GameConnected && stage != PlayerStage::InGame) || !X3SessionValid())
    {
        LOG_DEBUG("[{}] [Xigncode] yanıt atlandı: oyun/X3 oturumu artık geçerli değil", GetName());
        return;
    }
    if (response.response.size() > 512)
    {
        LOG_WARN("[{}] [Xigncode] geçersiz yanıt boyutu: {} (en fazla 512)", GetName(), response.response.size());
        return;
    }

    std::array<uint8, 512> buffer{};
    std::copy(response.response.begin(), response.response.end(), buffer.begin());
    Packet packet(WIZ_XIGNCODE);
    packet << static_cast<uint16>(buffer.size());
    packet.append(buffer.data(), buffer.size());
    if (!SendGame(packet))
    {
        LOG_WARN("[{}] [Xigncode] oyun sunucusuna yanıt gönderilemedi: request={}", GetName(), response.requestId);
        return;
    }
    LOG_DEBUG("[{}] [Xigncode] oyun sunucusuna yanıt gönderildi: request={} responseSize={}", GetName(),
        response.requestId, response.response.size());
}

// WIZ_SEL_NATION yanıtı: tek bayt, 1/2 = kabul edilen ulus
void PlayerCharacter::RecvSelectNation(Packet& packet)
{
    if (!m_creation.pending || m_creation.pendingOpcode != WIZ_SEL_NATION || packet.size() != 1)
    {
        LOG_WARN("[{}] Beklenmeyen WIZ_SEL_NATION yanıtı: {}", GetName(), packet.ToHex());
        return;
    }
    const uint8 status = packet.contents()[0];
    m_creation.pending = false;
    m_creation.pendingOpcode = 0;
    m_loginTimer.cancel();
    if (status == 1 || status == 2)
    {
        m_creation.nation = status;
        UpdateInfo([status](CharacterInfo& info) { info.nation = GameData::Get().NationName(status); });
        CreationResult("nation", status, true, "");
        LOG_INFO("[{}] Ulus seçildi: {}", GetName(), GameData::Get().NationName(status));
        RequestCharacterList();
        return;
    }
    CreationResult("nation", status, false, NationErrorText(status));
    AskNation("");
}

// WIZ_NEW_CHAR yanıtı: tek bayt, 0 = başarılı
void PlayerCharacter::RecvNewCharacter(Packet& packet)
{
    if (!m_creation.pending || m_creation.pendingOpcode != WIZ_NEW_CHAR || packet.size() != 1)
    {
        LOG_WARN("[{}] Beklenmeyen WIZ_NEW_CHAR yanıtı: {}", GetName(), packet.ToHex());
        return;
    }
    const uint8 status = packet.contents()[0];
    m_creation.pending = false;
    m_creation.pendingOpcode = 0;
    m_loginTimer.cancel();
    if (status == 0)
    {
        CreationResult("create", 0, true, "");
        LOG_INFO("[{}] Karakter oluşturuldu; liste yenileniyor", GetName());
        RequestCharacterList(); // yeni liste gelince seçim tekrar sorulur
        return;
    }
    CreationResult("create", status, false, CreationErrorText(status, "Karakter oluşturulamadı"));
    LOG_WARN("[{}] Karakter oluşturulamadı (durum {})", GetName(), status);
    SelectCharacter(); // listeyi ve hatayı tekrar göster
}

void PlayerCharacter::RecvLoadingLogin(Packet& packet)
{
    LOG_DEBUG("[{}] WIZ_LOADING_LOGIN: {}", GetName(), packet.ToHex());
}

void PlayerCharacter::RecvAllCharInfo(Packet& packet)
{
    auto slots = m_flow.settings.protocol.IsKo1298() ? ParseCharacterSlots1298(packet) : ParseCharacterSlots(packet);
    if (slots.empty())
    {
        if (m_loginStep == LoginStep::CharacterList)
            FailLogin("Karakter listesi alınamadı");
        return;
    }

    std::string names;
    for (const auto& slot : slots)
        if (!slot.name.empty())
            names += (names.empty() ? "" : ", ") + std::format("{} (Lv {})", slot.displayName, slot.level);
    LOG_INFO("[{}] Karakterler: {}", GetName(), names.empty() ? "(boş)" : names);

    if (m_loginStep != LoginStep::CharacterList)
        return;
    m_loginTimer.cancel();
    CloseLogin(); // ManagerApp: oyun girişi bitti, lobi bağlantısı şimdi bırakılır
    m_flow.characters = std::move(slots);
    SelectCharacter();
}

void PlayerCharacter::RecvSelectCharacter(Packet& packet)
{
    uint8 result = 0;
    packet >> result;
    if (m_loginStep != LoginStep::CharacterSelect)
        return;
    if (result != 1)
    {
        if (m_flow.settings.protocol.IsKo1298() && packet.remaining() >= 1)
        {
            uint8 reason = 0;
            packet >> reason;
            if (reason == 1 && packet.remaining() >= 2)
            {
                uint16 limit = 0;
                packet >> limit;
                FailLogin(std::format("Aynı IP adresinden en fazla {} karakter oyunda olabilir", limit));
                return;
            }
            FailLogin(std::format("Karakter seçimi reddedildi (kod {}, neden {}, paket: {})", result, reason, packet.ToHex()));
            return;
        }
        FailLogin(std::format("Karakter seçimi reddedildi (kod {})", result));
        return;
    }

    if (m_flow.settings.protocol.IsKo1298())
    {
        // 1298: [u8 result=1][u8 zone][u16 x][u16 z][i16 y][u8 victoryNation]
        if (packet.remaining() >= 7)
        {
            uint8 zone = 0;
            uint16 x = 0, z = 0;
            int16 y = 0;
            packet >> zone >> x >> z >> y;
            LOG_INFO("[{}] 1298 doğuş noktası: zone={} x={:.1f} z={:.1f} y={:.1f}", GetName(), int(zone), x / 10.0, z / 10.0, y / 10.0);
            m_world.Reset(0, zone, {x / 10.f, y / 10.f, z / 10.f});
            EnsureNavigation();
            PublishWorld();
        }
        SetLoginStep(LoginStep::GameStart);
        m_flow.packetsAfterGameStart = 0;
        SendGame(MakeGameStartPacket1298(1));
        ArmLoginTimer(std::chrono::seconds(4), FlowWait::GameStart1);
        return;
    }

    if (packet.size() >= 9)
    {
        uint16 zone = 0, x = 0, z = 0, y = 0;
        packet >> zone >> x >> z >> y;
        LOG_INFO("[{}] Doğuş noktası: zone={} x={:.1f} z={:.1f} y={:.1f}", GetName(), zone, x / 10.0, z / 10.0, y / 10.0);
        m_world.Reset(0, zone, {x / 10.f, static_cast<int16>(y) / 10.f, z / 10.f});
        EnsureNavigation();
        PublishWorld();
    }

    // ManagerApp selectCharacter: GAMESTART 1 -> 4 sn -> GAMESTART 2 + kısayol isteği -> 4 sn -> veri geldiyse oyunda
    SetLoginStep(LoginStep::GameStart);
    m_flow.packetsAfterGameStart = 0;
    SendGame(MakeGameStartPacket(1, m_flow.settings.tradeState, m_flow.character.name));
    ArmLoginTimer(std::chrono::seconds(4), FlowWait::GameStart1);
}

void PlayerCharacter::RecvGameStart(Packet& /*packet*/)
{
    LOG_DEBUG("[{}] WIZ_GAMESTART yanıtı alındı", GetName());
    if (m_flow.settings.protocol.IsKo1298() && m_loginStep == LoginStep::GameStart)
    {
        // 1298: sunucu WIZ_GAMESTART döndüğünde istemci GAMESTART(2) gönderir ve dünyaya girer
        SendGame(MakeGameStartPacket1298(2));
        EnterGame();
    }
}

void PlayerCharacter::RecvSpeedHackCheck(Packet& packet)
{
    LOG_DEBUG("[{}] WIZ_SPEEDHACK_CHECK: {}", GetName(), packet.ToHex());
}

void PlayerCharacter::RecvCharacterState(Packet& packet)
{
    // MYINFO GAMESTART 1'den sonra gelir; değişim paketleri oyundayken alanları tek tek günceller.
    std::string error;
    const uint64 expBefore = m_state.experience, maxExpBefore = m_state.maxExperience;
    const uint8 levelBefore = m_state.level;
    const uint32 coinsBefore = m_state.coins;
    const bool loadedBefore = m_state.loaded;
    // Görev ödülü vb. eşya artışı (WIZ_ITEM_COUNT_CHANGE) ekranda gösterilir
    const bool countChange = loadedBefore && packet.GetOpcode() == WIZ_ITEM_COUNT_CHANGE;
    const auto totalsBefore = countChange ? InventoryTotals() : std::unordered_map<uint32, int64_t>{};
    if (!m_state.Apply(packet, &error))
    {
        if (!error.empty())
            LOG_WARN("[{}] 0x{:02X} durum paketi okunamadı: {} ({})", GetName(), packet.GetOpcode(), error, packet.ToHex());
        return;
    }
    if (loadedBefore && packet.GetOpcode() != WIZ_MYINFO)
        CountProgress(expBefore, levelBefore, maxExpBefore, coinsBefore);
    // 94E890 tarayıcısı: EXP (kip 2 hariç) ve gerçek seviye değişiminde kendiliğinden görev bildirimi
    if (!m_state.isKo1298 && packet.GetOpcode() == WIZ_EXP_CHANGE && packet.size() > 0 && packet.contents()[0] != 2)
        QueueAutomaticQuest("experience");
    else if (!m_state.isKo1298 && packet.GetOpcode() == WIZ_LEVEL_CHANGE && m_state.level != levelBefore)
        QueueAutomaticQuest("level");
    if (!m_progress.replies.empty())
        FlushQuestReplies(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (countChange)
        PushItemGains(totalsBefore);
    if (packet.GetOpcode() == WIZ_MYINFO)
        LOG_INFO("[{}] Karakter bilgisi alındı: {} Lv{} · {} Noah", GetName(), m_state.name, int(m_state.level), m_state.coins);
    else if (packet.GetOpcode() == WIZ_WAREHOUSE)
        LOG_INFO("[{}] Banka okundu: {} Noah", GetName(), m_state.bankCoins);
    else if (packet.GetOpcode() == WIZ_VIP_STORAGE)
        LOG_INFO("[{}] VIP depo okundu", GetName());
    UpdateInfo([this](CharacterInfo& info) { m_state.Fill(info); });
    ++m_world.revision; // panel: puanlar, statlar, cüzdan
}

void PlayerCharacter::RecvUnhandled(SlotId slot, Packet& packet)
{
    if (slot == GameSlot && m_gate.waitingList && m_gate.unknown.size() < 4)
    {
        std::string hex = packet.ToHex();
        if (hex.size() > 120)
            hex = hex.substr(0, 120) + "…";
        m_gate.unknown.push_back(hex);
    }
    LOG_DEBUG("[{}] {} paketi 0x{:02X} ({} byte): {}", GetName(), slot == LoginSlot ? "Login" : "Game",
        packet.GetOpcode(), packet.WireSize(), packet.ToHex());
}
