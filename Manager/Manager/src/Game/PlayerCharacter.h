#pragma once

#include "Game/CharacterCreation.h"
#include "Game/CharacterInfo.h"
#include "Game/Assistant.h"
#include "Game/CharacterState.h"
#include "Game/Combat.h"
#include "Game/GamePacketRouter.h"
#include "Game/Loot.h"
#include "Game/Merchant.h"
#include "Game/Progress.h"
#include "Game/Services.h"
#include "Game/Social.h"
#include "Game/Movement.h"
#include "Game/Navigation.h"
#include "Game/WorldState.h"
#include "Game/LoginPackets.h"
#include "Game/ProtocolProfile.h"
#include "Net/Packet.h" // Packet + EGamePacketOpcodes (WIZ_*, OP_*)
#include "Net/SocketHolder.h"
#include "Net/X3Client.h"

#include <atomic>
#include <deque>
#include <unordered_map>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Oyuncunun bağlantı aşamaları.
// Offline -> LoginConnecting -> LoginConnected -> LoginAuthorized -> GameConnecting -> GameConnected -> InGame
enum class PlayerStage : uint8_t
{
    Offline,
    LoginConnecting,
    LoginConnected,
    LoginAuthorized,  // Login sunucusu girişi onayladı; Game aşamasına geçilebilir.
    GameConnecting,
    GameConnected,
    InGame,
};

const char* ToString(PlayerStage stage);

// Otomatik giriş akışının adımı (StartLogin). PlayerStage'in ayrıntısıdır.
enum class LoginStep : uint8_t
{
    Idle,
    X3Approval,       // X3 sunucusu hesabın HWID'ini onaylamalı; onaysız giriş yapılmaz
    LobbyConnect,     // lobi TCP bağlantısı (loginPort 0 ise 15100-15115 taranır)
    LobbyHandshake,   // OP_KEY_REQ (F2) -> anahtar
    LobbyAuth,        // OP_WORLD_LOGIN (F3)
    Otp,              // lobi 0x10 döndü: 6 haneli OTP kodu Web'den bekleniyor (player.otp)
    ServerList,       // OP_SERVER_LIST (F5) -> OP_FD
    ServerSelect,     // hesapta sunucu/kanal kayıtlı değil: Web'den seçim bekleniyor (player.selectServer)
    GameConnect,      // oyun sunucusu TCP bağlantısı
    GameHandshake,    // WIZ_VERSION_CHECK (2B) -> anahtar
    GameLogin,        // WIZ_LOGIN
    Captcha,          // WIZ_CAPTCHA: OCR ile çözülüp kabul edilene kadar karakter listesi beklenir
    NationSelect,     // hesapta ulus yok: Web'den ulus seçimi bekleniyor (player.selectNation)
    CharacterList,    // WIZ_LOADING_LOGIN + WIZ_ALLCHAR_INFO_REQ
    CharacterChoose,  // hesapta karakter kayıtlı değil: Web'den seçim bekleniyor (player.selectCharacter)
    CharacterSelect,  // WIZ_SEL_CHAR
    GameStart,        // WIZ_GAMESTART 1 -> 2
    InGame,
    Failed,
};

const char* ToString(LoginStep step);

// Otomatik giriş ayarları (player.start).
struct LoginSettings
{
    std::string loginHost;
    uint16 loginPort = 0;        // 0: 15100-15115 taranır (sonuç host bazında önbelleğe alınır)
    uint16 gamePort = 15001;
    std::string account;
    std::string password;        // PW-TOKEN'a çevrildikten sonra bellekten silinir
    std::string hwid;            // X3 aktifse GUID olarak önerilir (35 karakter); X3 kapalıysa opsiyonel
    std::string userAgent;       // HTTP header User-Agent (opsiyonel)
    ProtocolConfig protocol = ProtocolConfig::UskoModern();
    X3Config x3;
    // Captcha OCR sunucusu (HTTP, POST /api/recognize/tga). Boşsa captcha gelince giriş durur.
    std::string captchaHost;
    uint16 captchaPort = 0;
    // Hesapla ilişkilendirilmiş seçimler. Boşsa liste TCP ile alınır ve seçim Web'den sorulur.
    std::string serverName;      // sunucu (F5 kaydındaki aile adı, "Aile|Kanal" ise '|' öncesi)
    std::string channelName;     // kanal ('|' sonrası)
    std::string characterName;
    uint16 zoneOverride = 0;     // 0: karakterin kayıtlı bölgesi
    uint8 tradeState = 0;
    ProxyConfig proxy;
    std::chrono::seconds heartbeat{10};       // WIZ_SPEEDHACK_CHECK tip 0
    std::chrono::seconds heartbeatLong{1000}; // WIZ_SPEEDHACK_CHECK tip 1
    // Oyundayken bağlantı koparsa aynı sunucu / kanal / karaktere yeniden giriş (eski NativeReconnect: 5 sn)
    bool relog = true;
    int relogDelaySeconds = 5;
};

// İki aşamalı bağlantı yapan oyuncu: önce Login (lobi) sunucusu, sonra Game sunucusu.
// Elle kullanım: ConnectLogin -> MarkLoginAuthorized -> ConnectGame -> MarkInGame
// Otomatik kullanım: StartLogin (lobi -> sunucu listesi -> oyun girişi -> karakter seçimi -> oyun)
// Tüm paket/akış işleri holder strand'i üzerinde, sırayla çalışır.
class PlayerCharacter : public SocketHolder
{
public:
    enum Slot : SlotId
    {
        LoginSlot = 0,
        GameSlot = 1,
    };

    static constexpr uint16 kLobbyPortFirst = 15100;
    static constexpr uint16 kLobbyPortLast = 15115;

    using StageListener = std::function<void(PlayerCharacter&, PlayerStage oldStage, PlayerStage newStage)>;

    PlayerCharacter(asio::io_context& io, std::string name);
    ~PlayerCharacter() override;

    // --- Otomatik giriş (Connect akışı) ---
    bool StartLogin(LoginSettings settings, std::string* error = nullptr);
    LoginStep GetLoginStep() const { return m_loginStep; }
    // ServerSelect / CharacterChoose adımında Web'den gelen seçim (index: ToJson "choices" listesindeki index)
    bool ChooseServer(int index, std::string* error = nullptr);
    bool ChooseCharacter(int slot, std::string* error = nullptr);
    // NationSelect adımında ulus (1 Karus, 2 El Morad); CharacterChoose adımında boş slota karakter oluşturma.
    // Doğrulama hatası error'a yazılır ve false döner; sunucu yanıtı ToJson "choices.creation.result"ta görünür.
    bool ChooseNation(int nation, std::string* error = nullptr);
    // Ulus / karakter seçiminden sunucu listesine döner (istemcideki Geri); oyun bağlantısı kapanır
    bool BackToServerSelect(std::string* error = nullptr);
    // Otp adımında 6 haneli kod (OP_OTP); hata error'a yazılır
    bool SubmitOtp(const std::string& code, std::string* error = nullptr);
    bool CreateCharacter(nlohmann::json payload, std::string* error = nullptr);

    // --- Aşama 1: Login ---
    bool ConnectLogin(const std::string& host, uint16_t port, const ProxyConfig& proxy = {}, std::string* error = nullptr);
    // Login sunucusu girişi kabul ettiğinde (paket işleyicinizden) çağırın.
    bool MarkLoginAuthorized();

    // --- Aşama 2: Game (yalnızca LoginAuthorized durumunda) ---
    bool ConnectGame(const std::string& host, uint16_t port, const ProxyConfig& proxy = {}, std::string* error = nullptr);
    // Game sunucusuna giriş tamamlandığında çağırın.
    bool MarkInGame();

    void Disconnect();
    // Oyundaki karakteri bağlantıyı kesip aynı sunucu / kanal / karaktere yeniden sokar (relog bilgisi oyuna girişte saklanır)
    bool Relog(std::string* error = nullptr);
    void CloseLogin() { CloseSocket(LoginSlot); }

    bool SendLogin(const Packet& packet) { return SendTo(LoginSlot, packet); }
    bool SendGame(const Packet& packet) { return SendTo(GameSlot, packet); }
    bool SendRaw(Slot slot, std::vector<uint8_t> bytes) { return SendRawTo(slot, std::move(bytes)); }

    PlayerStage GetStage() const { return m_stage; }
    bool IsLoginAuthorized() const;

    void SetStageListener(StageListener listener);
    nlohmann::json ToJson() const;     // özet (status mesajı)
    nlohmann::json DetailsJson() const; // envanter/banka listeleri dahil

    // Oyun içi eylemler (player.action): hedef seçimi, yeniden doğma, kasabaya dönüş ...
    // Strand üzerinde çalışır; geçersiz istekte std::runtime_error fırlatır.
    nlohmann::json ExecuteAction(const std::string& action, const nlohmann::json& args);
    static nlohmann::json DescribeActions();
    // Harita bake'lerinin paylaşılan önbelleği (ManagerApp sahibi). Verilmezse yürüyüş düz çizgidir.
    void SetNavigation(NavigationService* service) { m_navService = service; }
    // Parti lideri hedefi için diğer karakterlere erişim (PlayerManager verir)
    void SetPeerTargetLookup(std::function<int32(const std::string& characterName)> lookup) { m_peerTarget = std::move(lookup); }
    // Aynı Manager'daki parti üyelerinin uzak (görüş dışı, aynı bölge) konumu
    void SetPeerPosLookup(std::function<std::optional<Position>(const std::string& characterName, uint16 zone)> lookup) { m_peerPos = std::move(lookup); }
    // Aynı Manager'daki parti liderinin hizmet gezisi (satış/tamir/ikmal/banka) durumu
    void SetPeerTripLookup(std::function<bool(const std::string& characterName)> lookup) { m_peerTrip = std::move(lookup); }
    bool IsOnServiceTrip() const { return m_publicTripActive.load(); }
    // Aynı Manager'daki karakterler arası 0ms atomik kutu kilidi (çift loot / boş kutu ban koruması)
    struct PeerLootCoord
    {
        std::function<bool(uint16 zone, uint32 bundleId, uint32 selfId)> tryClaim;
        std::function<void(uint16 zone, uint32 bundleId, uint32 selfId)> release;
        std::function<void(uint16 zone, uint32 bundleId)> retire;
        std::function<bool(uint16 zone, uint32 bundleId)> isRetired;
    };
    void SetPeerLootCoord(PeerLootCoord coord) { m_peerLoot = std::move(coord); }
    // Aynı Manager'da bu adla oyunda bir karakter var mı (parti davetini kabul)
    void SetPeerCheck(std::function<bool(const std::string& characterName)> check) { m_isPeer = std::move(check); }
    int32 PublicTarget() const { return m_publicTarget; }
    struct PublicPosition
    {
        uint16 zone = 0;
        Position pos;
        bool valid = false;
    };
    PublicPosition GetPublicPosition() const
    {
        std::lock_guard lock(m_errorMutex);
        return m_publicPos;
    }
    // Çevredeki NPC/oyuncu listeleri dahil dünya ayrıntısı (strand üzerinde kopyalanır)
    nlohmann::json WorldJson();

    // Oyun içi karakter verisi. Paket işleyicilerinden:
    //   UpdateInfo([&](CharacterInfo& info) { info.level = level; info.gold = gold; });
    void UpdateInfo(const std::function<void(CharacterInfo&)>& update);
    CharacterInfo GetInfo() const;

protected:
    // ---- Yönlendirme noktaları ----
    virtual void OnLoginConnected();
    virtual void OnGameConnected();
    virtual void HandleLoginPacket(Packet& packet);
    virtual void HandleGamePacket(Packet& packet);

    // ---- Dispatcher (PlayerCharacterRecv.cpp): sunucudaki CUser::HandlePacket yapısı ----
    // Aşamalar birikimlidir: giriş öncesi paketler her zaman, karakter seçimi/yükleme paketleri
    // oyun sunucusuna bağlıyken, oyun paketleri yalnızca oyundayken işlenir.
    bool DispatchLobby(Packet& packet);
    bool DispatchPreLogin(Packet& packet);
    bool DispatchCharacterSelect(Packet& packet);
    bool DispatchLoading(Packet& packet);
    bool DispatchInGame(Packet& packet);

    // Her case tek bir Recv* fonksiyonuna dallanır. Türetilmiş sınıfta override edilebilir;
    // akışın ilerlemesi için temel sınıf sürümünü çağırın.
    virtual void RecvLobbyKey(Packet& packet);          // OP_KEY_REQ (F2)
    virtual void RecvWorldLogin(Packet& packet);        // OP_WORLD_LOGIN (F3) / F4
    virtual void RecvServerList(Packet& packet);        // OP_SERVER_LIST (F5)
    virtual void RecvLobbyNotice(Packet& packet);       // OP_NOTICE (F6)
    virtual void RecvOtp(Packet& packet);               // OP_OTP (FA)
    virtual void RecvVersionCheck(Packet& packet);      // WIZ_VERSION_CHECK
    virtual void RecvLogin(Packet& packet);             // WIZ_LOGIN
    virtual void RecvCaptcha(Packet& packet);           // WIZ_CAPTCHA
    virtual void RecvXigncode(Packet& packet);          // WIZ_XIGNCODE -> X3 köprüsü
    virtual void RecvLoadingLogin(Packet& packet);      // WIZ_LOADING_LOGIN
    virtual void RecvSelectNation(Packet& packet);      // WIZ_SEL_NATION
    virtual void RecvNewCharacter(Packet& packet);      // WIZ_NEW_CHAR
    virtual void RecvAllCharInfo(Packet& packet);       // WIZ_ALLCHAR_INFO_REQ
    virtual void RecvSelectCharacter(Packet& packet);   // WIZ_SEL_CHAR
    virtual void RecvGameStart(Packet& packet);         // WIZ_GAMESTART
    virtual void RecvSpeedHackCheck(Packet& packet);    // WIZ_SPEEDHACK_CHECK
    virtual void RecvCharacterState(Packet& packet);    // WIZ_MYINFO ve *_CHANGE paketleri -> Karakter tablosu
    virtual void RecvWorld(Packet& packet);             // konum, bölge, çevredeki aktörler, hedef HP (WorldState)
    virtual void RecvUnhandled(SlotId slot, Packet& packet);

    // SocketHolder
    std::unique_ptr<IPacketFramer> CreateFramer(SlotId slot) override;
    void OnSocketConnected(SlotId slot) override;
    void OnSocketConnectFailed(SlotId slot, const asio::error_code& ec) override;
    void OnSocketPacket(SlotId slot, Packet& packet) override;
    void OnSocketDisconnected(SlotId slot, const asio::error_code& ec) override;

    // Akış yardımcıları (strand üzerinde)
    bool IsLoginFlowActive() const;
    // final: tekrar denemenin anlamı olmayan hata (ayar/X3/süre); oyun aşamasında da sunucu listesine dönülmez
    void FailLogin(const std::string& reason, bool final = false);

private:
    // ---- Connect akışı (PlayerCharacterLogin.cpp)
    struct LoginFlow
    {
        LoginSettings settings;
        std::string passwordToken;
        bool scanning = false;
        uint16 lobbyPort = 0;
        std::vector<ServerEntry> servers;
        bool askServer = false;       // oyun girişi reddedildi: kayıtlı sunucuya otomatik bağlanma, liste sorulur
        std::vector<CharacterSlot> characters;
        CharacterSlot character;
        uint64 packetsAfterGameStart = 0;
        bool scanOwner = false;       // bu karakter host'un lobi portunu tarıyor (aynı anda tek tarayıcı)
        bool loadingSent = false;     // WIZ_LOADING_LOGIN bir kez gönderilir
        std::chrono::steady_clock::time_point loginSentAt; // WIZ_LOGIN gönderim anı (2.5 sn toplama)
        uint64 x3Generation = 0;   // onayı veren X3 bağlantı denemesi
        uint64 gameGeneration = 0; // her oyun bağlantısında artar (X3 istek bağlamı)
        std::string chosenServer, chosenChannel; // bağlanılan sunucu (relog için)
        std::string otpAuth; // OTP onayı: lobi ve oyun girişine eklenir
        bool kickRetried = false; // 1298 AUTH_IN_GAME -> WIZ_KICKOUT bir kez denenir
        std::chrono::steady_clock::time_point lastLongHeartbeat;
        std::string error;
    };

    void BeginLogin(LoginSettings settings, std::string passwordToken = {});
    void KickOnlineSession1298(const std::string& host, uint16 port);
    void ScheduleRelog(const char* reason);
    void StartX3();
    void StopX3();
    void ContinueToLobby();
    bool X3SessionValid() const;
    uint32 SendXigncodeRequest(const Bytes& input);
    void OnX3Response(const X3Response& response);

    // ---- Captcha (PlayerCharacterCaptcha.cpp; ManagerApp CaptchaFlow + OCR)
    struct CaptchaState
    {
        std::string phase = "idle"; // idle | solving | awaiting-result | cooldown | awaiting-image | solved
        bool active = false;
        uint8 answerSub = 2;        // görüntü alt kodu 1 -> cevap 2, 6 -> 7
        uint64 challenge = 0;
        unsigned attempts = 0;
        Bytes image;
        std::string message;
    };
    void OnCaptchaImage(const Packet& packet, uint8 sub);
    void OnCaptchaResult(bool accepted);
    void SolveCaptcha();
    void CaptchaFailed(const std::string& message);
    void ArmCaptchaTimer(std::chrono::milliseconds delay, uint64 challenge, const char* phase);
    void OnCaptchaAccepted();
    void ResetCaptcha();
    void PublishCaptcha();
    void ConnectLobby(uint16 port);
    void NextLobbyPort(const char* reason);
    void SelectServer(const std::string& note = {});
    // reason boşsa kullanıcı isteğiyle dönüştür (uyarı/popup yok); doluysa not + choices.alert olarak gösterilir
    void ReturnToServerSelect(const std::string& reason);
    void ConnectToServer(const ServerEntry& server);
    void SelectCharacter();
    void SelectCharacterSlot(const CharacterSlot& slot);
    void AskForChoice(LoginStep step, nlohmann::json choices, const std::string& note);
    void AskNation(const std::string& note);
    void CreationResult(const std::string& operation, unsigned status, bool success, const std::string& message);
    std::string RunOnStrand(const std::function<std::string()>& work);
    void ClearChoices();
    void EnterGame();
    void SetLoginStep(LoginStep step);
    // Zamanlayıcı bittiğinde ne yapılacağı: zaman aşımı veya ManagerApp'teki sabit bekleme adımları
    enum class FlowWait : uint8_t
    {
        Timeout,     // adım zaman aşımı -> giriş durur
        ScanWait,    // başka karakter lobi portunu tarıyor
        LoginDrain,  // WIZ_LOGIN sonrası 2.5 sn paket toplama (captcha var mı?)
        LoadingDelay,// WIZ_LOADING_LOGIN sonrası 150 ms -> WIZ_ALLCHAR_INFO_REQ
        GameStart1,  // WIZ_GAMESTART 1 sonrası 4 sn -> WIZ_GAMESTART 2
        GameStart2,  // WIZ_GAMESTART 2 sonrası 4 sn -> veri geldiyse oyunda
        CreationReply, // WIZ_SEL_NATION / WIZ_NEW_CHAR yanıtı 15 sn beklenir
    };
    void ArmLoginTimer(std::chrono::milliseconds timeout, FlowWait wait = FlowWait::Timeout);
    void RequestCharacterList();
    void ReleaseLobbyScan();
    void OnLoginTimeout();
    void StartHeartbeat();
    void ScheduleHeartbeat();
    void StopLoginFlow();
    void SetStatus(const std::string& text, const char* level);

    // ---- Oyun içi (PlayerCharacterWorld.cpp)
    void RegisterGameHandlers();
    void StartGameTick();
    void ScheduleGameTick();
    void StopGameTick();
    void GameTick();
    void SendRegionRequests();
    void PublishWorld();
    nlohmann::json RunActionOnStrand(const std::function<nlohmann::json()>& work);
    nlohmann::json ActionTargetSelect(const nlohmann::json& args);
    nlohmann::json ActionRespawn(const nlohmann::json& args);
    nlohmann::json ActionTown(const nlohmann::json& args);
    nlohmann::json ActionSit(const nlohmann::json& args);
    nlohmann::json ActionMoveTo(const nlohmann::json& args);
    nlohmann::json ActionMoveStop(const nlohmann::json& args);

    // ---- Navigasyon ve yürüyüş (PlayerCharacterMovement.cpp)
    // Yürüyüşü kim başlattı: el ile (Web), otomasyon, hizmet gezisi ... Durdurma sahibine göre yapılır.
    using MoveDone = std::function<void(bool arrived, const std::string& error)>;
    // Hedefe rota ister (iş havuzunda hesaplanır) ve yürür. Önceki yürüyüş iptal edilir.
    void MoveTo(const Position& target, std::string owner, MoveDone done = {});
    // Adaylardan (sırayla) rotası bulunan ve rota sonu accept'i sağlayan ilk noktaya yürür. Katı nesnelerin (gate / portal)
    // merkezine rota çizilemez: çevresindeki noktalar denenir (eski GateApproachDestinations). Bake yoksa ilk adaya düz.
    void MoveToAny(std::vector<Position> candidates, std::function<bool(const Position& end)> accept, std::string owner, MoveDone done);
    // stopPacket: sunucuya dur paketi gönderilsin mi (ölüm/bölge değişiminde gönderilmez)
    void StopMoving(bool stopPacket, const std::string& reason);
    bool IsMoving() const { return m_motion.active || m_motion.pending; }
    void EnsureNavigation();
    void TickMovement(int64_t nowMs);
    void StartRoute(std::vector<Position> points, const std::string& mode);
    nlohmann::json MovementJson() const;
    nlohmann::json RouteJson() const; // kalan rota köşeleri (yalnız ayrıntıda; harita çizimi için)
    nlohmann::json SceneJson() const; // son ekran olayları (Web haritada efekt olarak gösterir)

    // ---- Savaş ve asistan (PlayerCharacterCombat.cpp). Hata durumunda boş olmayan açıklama döner.
    std::string SelectTarget(int32 targetId);
    std::string CastSkill(uint32 skillId, int32 targetId, const Position* aim = nullptr);
    std::string UseItem(uint32 itemId);
    std::string BasicAttack(uint32 targetId);
    bool SkillReady(uint32 skillId, int64_t now) const;
    float AttackRange(const NpcActor* target) const;
    void TickCombat(int64_t now);
    void TickAssistant(int64_t now);
    void OnCombatEvents(const WorldReply& reply);
    nlohmann::json CombatJson() const;
    nlohmann::json SkillBlocksJson() const;
    nlohmann::json ActionSkillUse(const nlohmann::json& args);
    nlohmann::json ActionItemUse(const nlohmann::json& args);
    nlohmann::json ActionAttackBasic(const nlohmann::json& args);
    nlohmann::json ActionBuffCancel(const nlohmann::json& args);
    nlohmann::json ActionAssistantConfigure(const nlohmann::json& args);
    nlohmann::json ActionAssistantStart(const nlohmann::json& args);
    nlohmann::json ActionAssistantStop(const nlohmann::json& args);
    nlohmann::json ActionAssistantLeaderTarget(const nlohmann::json& args);

    // ---- Loot ve NPC hizmetleri (PlayerCharacterServices.cpp)
    void RecvLoot(Packet& packet);
    void RecvServicePacket(Packet& packet);
    void TickLoot(int64_t now);
    bool LootBusy() const { return m_lootRun.bundle != 0; }
    void TickServices(int64_t now);
    bool StartTrip(std::vector<std::string> legs, const std::string& reason);
    void FinishTrip(const std::string& status, bool attention);
    void BuildTripOps();
    void TripOpFailed(const std::string& error);
    void RefreshInfo();
    nlohmann::json ServicesJson() const;
    nlohmann::json ActionLootConfigure(const nlohmann::json& args);
    nlohmann::json ActionServicesConfigure(const nlohmann::json& args);
    nlohmann::json ActionServicesRun(const nlohmann::json& args);
    nlohmann::json ActionServicesStop(const nlohmann::json& args);

    // ---- El ile eşya, banka, VIP depo ve dükkan işlemleri (PlayerCharacterItems.cpp)
    void RecvManualService(Packet& packet);
    void TickItems(int64_t now);
    void TickAutoEquip(int64_t now);
    void ApproachNpc(uint32 npcId, std::function<void(std::string error)> ready);
    void BeginItemOp(int64_t now);
    nlohmann::json ItemsJson() const;
    nlohmann::json ActionItemMove(const nlohmann::json& args);
    nlohmann::json ActionItemDelete(const nlohmann::json& args);
    nlohmann::json ActionBankOpen(const nlohmann::json& args);
    nlohmann::json ActionBankDeposit(const nlohmann::json& args);
    nlohmann::json ActionBankWithdraw(const nlohmann::json& args);
    nlohmann::json ActionBankCoins(const nlohmann::json& args);
    nlohmann::json ActionVipOpen(const nlohmann::json& args);
    nlohmann::json ActionVipDeposit(const nlohmann::json& args);
    nlohmann::json ActionVipWithdraw(const nlohmann::json& args);
    nlohmann::json ActionShopOpen(const nlohmann::json& args);
    nlohmann::json ActionShopBuy(const nlohmann::json& args);
    nlohmann::json ActionShopSell(const nlohmann::json& args);
    nlohmann::json ActionShopRepair(const nlohmann::json& args);
    nlohmann::json ActionNpcClose(const nlohmann::json& args);
    void RecvUpgrade(Packet& packet);
    void TickUpgrade(int64_t now);
    nlohmann::json UpgradeJson() const;
    nlohmann::json ActionUpgradeStart(const nlohmann::json& args);
    nlohmann::json ActionUpgradeStop(const nlohmann::json& args);
    void PushUpgradeLog(std::string line);

    // ---- Sohbet, parti, istek politikası (PlayerCharacterSocial.cpp)
    void RecvSocial(Packet& packet);
    void TickSocial(int64_t now);
    nlohmann::json SocialJson() const;
    void SendPartyInvite(const std::string& name);
    void PartyNotice(std::string text);
    nlohmann::json ActionRequestsConfigure(const nlohmann::json& args);
    nlohmann::json ActionChatConfigure(const nlohmann::json& args);
    nlohmann::json ActionChatSend(const nlohmann::json& args);
    nlohmann::json ActionChatPm(const nlohmann::json& args);
    nlohmann::json ActionPartyInvite(const nlohmann::json& args);
    nlohmann::json ActionPartyReply(const nlohmann::json& args);
    nlohmann::json ActionPartyLeave(const nlohmann::json& args);
    nlohmann::json ActionPartyKick(const nlohmann::json& args);
    nlohmann::json ActionFriendAdd(const nlohmann::json& args);
    nlohmann::json ActionArenaRequest(const nlohmann::json& args);
    nlohmann::json ActionTradeRequest(const nlohmann::json& args);
    nlohmann::json ActionTradeReply(const nlohmann::json& args);
    nlohmann::json ActionTradeAdd(const nlohmann::json& args);
    nlohmann::json ActionTradeDecide(const nlohmann::json& args);
    nlohmann::json ActionTradeCancel(const nlohmann::json& args);
    void ResetTrade(const std::string& phase = "idle", const std::string& result = {});
    nlohmann::json ActionUserInspect(const nlohmann::json& args);
    void RecvUserInfo(Packet& packet);

    // ---- Faz 7 ekleri (PlayerCharacterExtras.cpp): chat komutları, puan dağıtma, oturum sayaçları, Genie, madencilik
    void OnChatCommand(const SocialEvent& event);
    void TickExtras(int64_t now);
    void RecvExtras(Packet& packet);
    void CountProgress(uint64 expBefore, uint8 levelBefore, uint64 maxExpBefore, uint32 coinsBefore);
    // Ekran olayı: skill (aktör, skill, hedef), exp / coins / loyalty (miktar), item (eşya, adet), level (seviye)
    void PushScene(const char* kind, int32 actor, uint32 id, int64_t amount);
    std::unordered_map<uint32, int64_t> InventoryTotals() const;
    void PushItemGains(const std::unordered_map<uint32, int64_t>& before);
    nlohmann::json ExtrasJson() const;
    nlohmann::json ActionStatAdd(const nlohmann::json& args);
    nlohmann::json ActionSkillPointAdd(const nlohmann::json& args);
    nlohmann::json ActionGenie(const nlohmann::json& args);
    nlohmann::json ActionLootReLoot(const nlohmann::json& args);
    nlohmann::json ActionFriendsRefresh(const nlohmann::json& args);
    // Parti loot senkronu: parti sohbetinden gelen @KO* mesajı (true: işlendi)
    bool OnPartyLootChat(uint32 senderId, const std::string& text);
    void QueuePartyLoot(const char* kind, uint32 bundleId);
    void TickPartyLoot(int64_t now);
    // Asistanın Genie'yi başlatması / şarj etmesi
    void TickGenie(int64_t now);
    // Yürüyüş hızı (speed booster dahil)
    float RunSpeed() const;
    // Kendi olumsuz etki bitleri (bölge yeteneği + parti listesindeki kendi satırı)
    uint8 SelfEffects() const;
    // Bu etkileri kaldıran kullanılabilir cure skill'i
    uint32 CureSkillFor(uint8 effects, int64_t now) const;
    nlohmann::json ActionMining(const nlohmann::json& args);
    // Eğitim saati: oturma / seviye / ölüm değişince sıfırlanır (eski trainingClock)
    void TrainingClock(int64_t now);
    nlohmann::json ActionSessionReset(const nlohmann::json& args);

    // ---- Gate / warp (PlayerCharacterGates.cpp): Data.db NpcPosition (NpcType 5) gate'leri
    void RecvWarpList(Packet& packet);
    void TickGates(int64_t now);
    void OpenGate();
    nlohmann::json GatesJson() const;
    nlohmann::json ActionGateGo(const nlohmann::json& args);
    nlohmann::json ActionWarpSelect(const nlohmann::json& args);
    nlohmann::json ActionGateClose(const nlohmann::json& args);

    // ---- Pazar (PlayerCharacterMerchant.cpp): çevredeki pazarlar, ziyaret, kendi satış pazarı
    void RecvMerchant(Packet& packet);
    void RecvMerchantInOut(Packet& packet);
    void TickMerchant(int64_t now);
    nlohmann::json MerchantJson() const;
    nlohmann::json ActionMerchantPreview(const nlohmann::json& args);
    nlohmann::json ActionMerchantVisit(const nlohmann::json& args);
    nlohmann::json ActionMerchantBuy(const nlohmann::json& args);
    nlohmann::json ActionMerchantLeave(const nlohmann::json& args);
    nlohmann::json ActionMerchantOpen(const nlohmann::json& args);
    nlohmann::json ActionMerchantAdd(const nlohmann::json& args);
    nlohmann::json ActionMerchantRemove(const nlohmann::json& args);
    nlohmann::json ActionMerchantPublish(const nlohmann::json& args);
    nlohmann::json ActionMerchantClose(const nlohmann::json& args);
    void SendMerchantList(uint32 ownerId);

    // ---- İlerleme (PlayerCharacterProgress.cpp): görevler, başarımlar / unvanlar, dönüşüm, klan simgeleri
    void RecvQuest(Packet& packet);
    void RecvAchievement(Packet& packet);
    void RecvKnights(Packet& packet);
    void TickProgress(int64_t now);
    nlohmann::json ProgressJson() const;
    uint32 QuestHelperFor(uint16 questId, uint8 status) const;
    // ---- NPC / görev diyaloğu (PlayerCharacterDialog.cpp)
    // Eski questHelper: görev, durum, (NPC SSID grubu), sınıf ailesi ve ulusa uyan ilk Quest_Helper satırı
    uint32 QuestHelper(uint16 questId, int status, uint32 npcGroup = 0) const;
    void SetQuestStatus(uint16 id, uint8 status);
    void RefreshObjectives(uint16 id);
    void QueueQuestReply(uint8 subtype, uint16 id, uint32 helper);
    void QueueCompletedQuests(uint32 npcSsid);
    void QueueAutomaticQuest(const char* trigger);
    void FlushQuestReplies(int64_t now);
    void RecvDialog(Packet& packet);
    void RecvNpcSay(Packet& packet);
    void OpenQuestList(uint32 talkId, uint16 npcSsid);
    void FillExchange(QuestDialog& dialog, uint32 exchangeId);
    bool ActiveItemScript(const QuestDialog& dialog, uint32 helper) const;
    bool QuestInputCount(uint32 itemId, int64_t& current) const;
    void CloseNpcTalk(const std::string& reason);
    nlohmann::json DialogJson() const;
    nlohmann::json ProgressBoardJson() const;
    nlohmann::json ActionNpcTalk(const nlohmann::json& args);
    nlohmann::json ActionQuestSelect(const nlohmann::json& args);
    nlohmann::json ActionDialogSelect(const nlohmann::json& args);
    nlohmann::json ActionDialogClose(const nlohmann::json& args);
    nlohmann::json ActionQuestDetail(const nlohmann::json& args);
    nlohmann::json SendQuestRequest(uint8 sub, const nlohmann::json& args, std::initializer_list<uint8> allowed);
    std::string UseTransform(uint32 recordId);
    nlohmann::json ActionQuestComplete(const nlohmann::json& args);
    nlohmann::json ActionQuestCancel(const nlohmann::json& args);
    nlohmann::json ActionAchievementRefresh(const nlohmann::json& args);
    nlohmann::json ActionAchievementClaim(const nlohmann::json& args);
    nlohmann::json ActionAchievementTimed(const nlohmann::json& args);
    nlohmann::json ActionTitleSet(const nlohmann::json& args);
    nlohmann::json ActionTransform(const nlohmann::json& args);
    nlohmann::json ActionTransformAuto(const nlohmann::json& args);
    nlohmann::json ActionClanMark(const nlohmann::json& args);
    void SyncMerchantZone();

    static uint16 CachedLobbyPort(const std::string& host);
    static void SetCachedLobbyPort(const std::string& host, uint16 port);

    void SetStage(PlayerStage stage);
    bool TransitionStage(PlayerStage from, PlayerStage to);
    void NotifyStage(PlayerStage oldStage, PlayerStage newStage);

    std::atomic<PlayerStage> m_stage{PlayerStage::Offline};
    std::atomic<LoginStep> m_loginStep{LoginStep::Idle};
    std::atomic<LoginStep> m_failedStep{LoginStep::Idle}; // giriş hangi adımda başarısız oldu

    LoginFlow m_flow;            // yalnızca strand üzerinde
    FlowWait m_flowWait = FlowWait::Timeout;
    std::shared_ptr<X3Client> m_x3; // yalnızca strand üzerinde
    std::atomic<bool> m_x3Approved{false};
    uint64 m_flowGeneration = 0; // eski zamanlayıcıları elemek için
    asio::steady_timer m_loginTimer;
    asio::steady_timer m_heartbeatTimer;
    asio::steady_timer m_captchaTimer;
    asio::steady_timer m_relogTimer;
    struct Relog
    {
        bool armed = false;      // oyuna girildi, kopmada yeniden girilecek
        bool running = false;    // yeniden giriş sürüyor
        LoginSettings settings;  // şifresiz; sunucu / kanal / karakter dolu
        std::string token;       // şifreden türetilmiş giriş token'ı
        int attempts = 0;
    } m_relog;
    CaptchaState m_captcha;     // yalnızca strand üzerinde
    CharacterCreationState m_creation; // yalnızca strand üzerinde
    CharacterState m_state;            // oyun içi durum; yalnızca strand üzerinde
    WorldState m_world;                // dünya; yalnızca strand üzerinde
    GamePacketRouter m_router;         // yükleme ve oyun aşamasındaki opcode -> işleyici tablosu
    asio::steady_timer m_gameTimer;    // oyun tick'i (hedef HP yoklaması, kasaba gecikmesi, dünya yayını)
    struct GameClock
    {
        int64_t lastTargetPoll = 0; // steady ms
        int64_t townDueAt = 0;      // 0: bekleyen kasaba isteği yok
    } m_gameClock;
    uint64 m_publishedWorldRevision = ~uint64(0);

    std::atomic<NavigationService*> m_navService{nullptr};
    struct NavState
    {
        uint16 zone = 0;
        uint32 key = 0; // bake klasörü (NavigationService::BakeKey)
        std::string profile; // boş: USKO, "ko_1298": 1298/1299 haritaları
        std::shared_ptr<const NavMesh> mesh; // haritada kaldıkça bake bellekte kalır
        std::string status = "none";        // none | loading | ready | missing | error
        std::string error;
    } m_nav;
    struct Motion
    {
        MoveRoute route;
        MoveCadence cadence;
        bool active = false;
        bool pending = false;  // rota hesaplanıyor
        uint64 request = 0;    // eski rota yanıtlarını elemek için
        std::string owner;
        std::string mode;      // route | straight
        Position target;
        int64_t lastTick = 0;
        std::string lastError;
        MoveDone done;
    } m_motion;

    struct CombatState
    {
        uint32 castingSkill = 0;
        int64_t castEndsAt = 0;
        std::optional<Packet> completion; // büyü süresi bitince
        struct Delayed
        {
            int64_t at = 0;
            Packet packet;
        };
        std::vector<Delayed> delayed;     // mermi çarpması, gecikmeli iksir etkisi
        std::unordered_map<uint32, int64_t> readyAt; // skill -> yeniden kullanılabilir (steady ms)
        int64_t nextBasicAt = 0;
        int32 projectileToken = 0;
        bool sitting = false;
        int32 externalLeaderTarget = -1;
        int64_t externalLeaderTargetUntil = 0;
        bool externalLeaderOnTrip = false;
        int64_t externalLeaderOnTripUntil = 0;
    } m_combat;
    // Aynı Manager'daki karakterlerin hedefi (parti lideri modu): karakter adı -> hedef kimliği
    std::function<int32(const std::string&)> m_peerTarget;
    std::function<std::optional<Position>(const std::string&, uint16)> m_peerPos;
    std::function<bool(const std::string&)> m_peerTrip;
    std::atomic<bool> m_publicTripActive{false};
    PeerLootCoord m_peerLoot;
    std::function<bool(const std::string&)> m_isPeer;
    std::atomic<int32> m_publicTarget{-1};
    Assistant m_assistant;

    LootTracker m_loot;
    LootSettings m_lootSettings;
    struct LootRun
    {
        uint32 bundle = 0;      // üzerinde çalışılan kutu
        bool waiting = false;   // açma / alma yanıtı bekleniyor
        int64_t waitUntil = 0;
        int64_t settleUntil = 0; // yürüyüşten sonra kısa bekleme
        int64_t cooldownUntil = 0; // 1298 OPEN_TOO_FAST (result=6) sonrası 2 sn soğuma
        int64_t lastOpenAt = 0;    // iki 0x24 arası en az 600ms
        int64_t openedAt = 0;      // 0x24 açılışından ilk 0x26'ya en az 260ms
        int64_t lastTakeAt = 0;    // iki 0x26 arası en az 220ms
        uint32 walkBundle = 0;     // yürüyüş takılma koruması (5 sn)
        int64_t walkStartedAt = 0;
        uint32 deleteItem = 0;   // silme yanıtı bekleyen eşya
        uint8 deleteSlot = 0;
        int64_t nextDeleteAt = 0;
        std::string status;
        int64_t nextReLootAt = 0;
    } m_lootRun;
    struct PartyLoot
    {
        struct Claim
        {
            uint32 owner = 0;
            int64_t until = 0;
        };
        std::unordered_map<uint32, Claim> claims; // kutu -> sahiplenen üye
        uint32 own = 0;                           // duyurduğumuz kutu
        int64_t renewAt = 0;
        std::deque<std::string> out;
        int64_t nextSendAt = 0;
        uint64 sent = 0, received = 0;
    } m_partyLoot;

    ServiceSettings m_services;
    struct TripOp
    {
        enum class Kind : uint8_t { Sell, Repair, Buy, Deposit } kind = Kind::Sell;
        uint32 itemId = 0;
        uint8 slot = 0;      // envanter / ekipman yuvası
        uint8 storage = 2;   // tamir: 1 ekipman, 2 envanter
        uint16 count = 1;
        uint8 page = 0, shopSlot = 0, bankSlot = 0;
    };
    struct Trip
    {
        enum class Step : uint8_t { Town, Approach, Opening, Working, Chat, Returning };
        bool active = false;
        std::vector<std::string> legs; // repair | sell | supply | bank
        size_t leg = 0;
        Step step = Step::Approach;
        uint32 npcId = 0;
        uint32 groupId = 0;
        std::deque<TripOp> ops;
        bool waiting = false;
        int64_t waitUntil = 0;
        int failures = 0;
        int64_t nextAt = 0;
        Position returnTo;
        std::string status = "boşta";
        bool attention = false;
        Position townFrom;        // Town: ışınlanma konum değişiminden anlaşılır
        int64_t townDeadline = 0;
        int64_t settledAt = 0;    // Town onayı / sohbet sonrası bekleme başlangıcı
        int64_t bankDirectAt = 0; // banka adımı: Inn menüsü gelmezse depo doğrudan istenir
    } m_trip;
    std::unordered_set<uint32> m_unsellableItems; // Dükkanın reddettiği satılamaz eşya kimlikleri (oturum boyunca tekrar denenmez)
    // Satılacak mı: kural "sell" ya da (tümünü sat açıkken) korunmayan, satılabilir, ikmal listesinde olmayan eşya
    bool SellCandidate(const ItemSlot& item) const;

    // El ile yapılan eşya işlemi: sunucu onayı gelene kadar tek işlem bekler
    struct ItemOp
    {
        enum class Kind : uint8_t { None, Move, BankItem, BankCoins, VipItem, ShopBuy, ShopSell, Repair } kind = Kind::None;
        uint8 sub = 0;         // banka / VIP alt işlemi (2 koy, 3 al)
        uint8 direction = 0;   // WIZ_ITEM_MOVE yönü
        std::string from, to;  // depolar: inventory | equipment | costume | bank | vip
        size_t fromIndex = 0, toIndex = 0;
        uint32 itemId = 0;
        uint32 count = 0;
        int64_t waitUntil = 0;
        bool autoEquip = false;
        std::string label;
    } m_itemOp;
    int64_t m_autoEquipNextAt = 0;
    int64_t m_npcLearnNextAt = 0;
    std::unordered_map<uint32, int64_t> m_autoEquipFailUntil;
    std::deque<ItemOp> m_itemQueue; // tamir hepsi gibi sıralı işlemler
    struct NpcSession
    {
        uint32 npcId = 0;
        std::string kind;      // shop | bank
        uint32 groupId = 0;    // dükkan grubu (itemsell_table)
        bool open = false;
        bool waiting = false;
        int64_t waitUntil = 0;
        bool vipWaiting = false;
        // Banka: istemci gibi önce NPC olayı (Inn menüsü, WIZ_WAREHOUSE 16), sonra depo açma [1][npc].
        // Inn menüsü gelmezse bu zamanda depo doğrudan istenir (0: bekleme yok)
        int64_t bankDirectAt = 0;
        std::string lastResult;
    } m_npc;

    // Anvil eşya yükseltme (WIZ_ITEM_UPGRADE 0x5B, 1298 uyumlu)
    struct UpgradeRun
    {
        struct Entry
        {
            uint8 slot = 0;
            uint32 itemId = 0;
        };
        bool active = false;
        uint16 npcId = 0;
        bool isAccessory = false;
        int repeat = 1;
        int currentRep = 0;
        size_t itemIdx = 0;
        std::vector<Entry> items;
        std::vector<Entry> materials;
        bool waiting = false;
        int64_t waitUntil = 0;
        int64_t nextAt = 0;
        int succeeded = 0;
        int failed = 0;
        std::string status = "boşta";
        std::deque<std::string> logs;
    } m_upgrade;

    struct Extras
    {
        // Chat komutu yanıtları: (kategori, üye) sırası, 15 sn geçerli
        struct BuffRequest
        {
            int category = 0;   // buffType: 1 HP, 2 AC, 6 hız, 8 direnç; 101 cure, 102 TP, 103 escape
            uint32 memberId = 0;
            int64_t expiresAt = 0;
        };
        std::deque<BuffRequest> buffRequests;
        int64_t lastRequestAt[5] = {0, 0, 0, 0, 0}; // buff, ac, swift, resist, cure isteği
        uint8 zoneEffects = 0;                         // WIZ_ZONEABILITY 2 ile gelen olumsuz etkiler
        int64_t nextFriendRefreshAt = 0;
        int64_t nextGenieAt = 0;
        std::string genieStatus;
        int64_t nextInviteAt = 0;
        std::unordered_map<std::string, int64_t> invitedAt; // ad -> son davet (30 sn'de bir)
        // Oturum sayaçları
        int64_t startedAt = 0;
        uint64 expGained = 0;
        uint64 coinsGained = 0;
        uint64 loyaltyGained = 0;
        uint32 kills = 0;
        uint32 lastLoyalty = 0;
        bool loyaltyKnown = false;
        // Genie
        int geniePoints = -1;
        bool genieActive = false;
        // Madencilik / balıkçılık: 1 maden, 6 balık; 0 kapalı
        uint8 miningMode = 0;
        bool miningActive = false;
        int64_t nextAttemptAt = 0;
        int attemptIntervalMs = 5000;
        std::string miningStatus;
        // Eğitim (training): 10+ seviyede otururken sunucu WIZ_MINING 18 ile süre / tur / EXP bildirir (eski 7E4DC0)
        bool trainingRunning = false;
        int64_t trainingSince = 0;     // steady ms (süre yerelde ilerler)
        int64_t trainingElapsedMs = 0; // sunucunun geri yüklediği / sıfırladığı taban
        uint32 trainingCount = 0;
        uint32 trainingExp = 0;
    } m_extras;

    struct GateRun
    {
        struct Entry
        {
            int16 id = 0;
            std::string name, description;
            int16 zone = 0;
            uint32 cost = 0;
        };
        uint32 positionId = 0;  // NpcPosition kaydı
        uint32 eventId = 0, objectId = 0;
        std::string gateName;
        float x = 0, y = 0, z = 0;
        bool approaching = false;
        bool waitingList = false;
        bool waitingWarp = false;
        int64_t waitUntil = 0;
        std::vector<Entry> list;
        int16 autoWarp = 0;     // liste gelince otomatik seçilecek hedef (0: kullanıcı seçer)
        std::string autoWarpName;
        std::string status;
        int64_t openAt = 0;          // varıştan sonra kısa bekleme: gate bu anda açılır
        std::vector<std::string> unknown; // gate yanıtı beklenirken gelen tanınmayan paketler (teşhis)
        
    } m_gate;

    MerchantBoard m_merchant;
    ProgressBoard m_progress;
    struct SceneEvent
    {
        uint32 seq = 0;
        const char* kind = "";
        int32 actor = -1;
        uint32 id = 0;
        int64_t amount = 0;
    };
    std::deque<SceneEvent> m_scene; // en fazla 48
    uint32 m_sceneSeq = 0;

    // KS koruması: yaratık -> son vuran oyuncu (parti dışıysa asistan o yaratığa saldırmaz)
    struct Claim
    {
        uint32 attacker = 0;
        int64_t at = 0;
    };
    std::unordered_map<uint32, Claim> m_claims;

    nlohmann::json m_inspect; // son oyuncu bilgisi isteğinin yanıtı (WIZ_SURROUNDING_USER 2)

    SocialState m_social;
    RequestPolicy m_requests;
    ChatSettings m_chatSettings;
    struct SocialRun
    {
        int64_t nextRepeatAt = 0;
        std::string pmName, pmText; // hedef seçimi yanıtı bekleyen özel mesaj
        int64_t pmUntil = 0;
        uint32 inviterId = 0;       // el ile yanıt bekleyen parti daveti
        std::string inviterName;
        int64_t inviteUntil = 0;
        std::string partyNotice;    // son parti daveti sonucu (panelde gösterilir)
        int64_t partyNoticeUntil = 0;
        std::string invitedName;    // yanıtı beklenen giden davet
        uint64 publishedChat = 0;
    } m_socialRun;
    struct TradeOffer
    {
        uint8 slot = 0;
        uint32 itemId = 0;
        uint32 count = 0;
        int16 durability = 0;
    };
    struct TradeState
    {
        std::string phase = "idle"; // idle | incoming | waiting_agree | open | decided | done | cancelled | failed
        uint32 otherId = 0;
        std::string otherName;
        bool myDecided = false;
        bool otherDecided = false;
        bool autoReceiver = false;  // allowedNames'ten oto-kabul edildi: karşı taraf onaylayınca otomatik decide at
        uint32 myCoins = 0;
        uint32 otherCoins = 0;
        uint32 pendingCoins = 0;
        std::vector<TradeOffer> myOffers;
        std::vector<TradeOffer> otherOffers;
        std::string lastResult;
        int64_t deadlineAt = 0;
    } m_trade;
    bool m_loginAccepted = false; // WIZ_LOGIN kabul edildi; captcha çözülünce karakter listesi istenir

    mutable std::mutex m_errorMutex;
    std::string m_loginError;
    nlohmann::json m_choices;    // Web'e gösterilecek seçim listesi (m_errorMutex)
    nlohmann::json m_captchaJson; // captcha durumu (m_errorMutex)
    nlohmann::json m_worldSummary; // dünya özeti; revizyon değişince strand'de yenilenir (m_errorMutex)
    PublicPosition m_publicPos;    // aynı Manager içi parti lideri uzak takip konumu (m_errorMutex)

    mutable std::mutex m_infoMutex;
    CharacterInfo m_info;

    mutable std::mutex m_listenerMutex;
    StageListener m_stageListener;
};
