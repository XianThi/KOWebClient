#include "App/ManagerApp.h"
#include "Core/Logger.h"
#include "Core/ProcessStats.h"
#include "Data/GameData.h"
#include "Game/ProtocolProfile.h"
#include "Net/ServerProbe.h"

#include <algorithm>
#include <filesystem>
#include <thread>

#include <iostream>
#include <sstream>

#ifdef _WIN32
#include <process.h>
#define GET_PID() _getpid()
#else
#include <unistd.h>
#define GET_PID() getpid()
#endif

using nlohmann::json;

namespace
{
    std::string UrlEncode(const std::string &text)
    {
        static const char *digits = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : text)
        {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            {
                out.push_back(static_cast<char>(c));
            }
            else
            {
                out.push_back('%');
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0x0F]);
            }
        }
        return out;
    }

    // Loglanacak komut argümanlarında şifreleri gizler (iç içe nesneler dahil).
    json RedactSecrets(const json &value)
    {
        if (value.is_object())
        {
            json out = json::object();
            for (auto it = value.begin(); it != value.end(); ++it)
            {
                const bool secret = it.key() == "password" || it.key() == "passwordToken" || it.key() == "token";
                out[it.key()] = secret ? json("***") : RedactSecrets(it.value());
            }
            return out;
        }
        if (value.is_array())
        {
            json out = json::array();
            for (const auto &item : value)
                out.push_back(RedactSecrets(item));
            return out;
        }
        return value;
    }

    uint16_t RequirePort(const json &args, const char *key)
    {
        int64_t port = RequireInt(args, key);
        if (port <= 0 || port > 65535)
            throw CommandError(std::format("'{}' geçerli bir port olmalı (1-65535)", key));
        return static_cast<uint16_t>(port);
    }

    // Opsiyonel "proxy" argümanı: {"type":"socks5|socks4|http","host":"..","port":1080,"username":"..","password":".."}
    ProxyConfig ParseProxy(const json &args)
    {
        ProxyConfig proxy;
        auto it = args.find("proxy");
        if (it == args.end() || it->is_null())
            return proxy;
        if (!it->is_object())
            throw CommandError("'proxy' bir nesne olmalı");

        const json &p = *it;
        std::string type = OptionalString(p, "type", "socks5");
        if (type == "socks5")
            proxy.type = ProxyConfig::Type::Socks5;
        else if (type == "socks4" || type == "socks4a")
            proxy.type = ProxyConfig::Type::Socks4;
        else if (type == "http")
            proxy.type = ProxyConfig::Type::Http;
        else
            throw CommandError("Proxy tipi 'socks5', 'socks4' veya 'http' olmalı");

        proxy.host = RequireString(p, "host");
        proxy.port = RequirePort(p, "port");
        proxy.username = OptionalString(p, "username", "");
        proxy.password = OptionalString(p, "password", "");
        return proxy;
    }

    LogLevel ParseLogLevel(const std::string &text)
    {
        if (text == "info")
            return LogLevel::Info;
        if (text == "warning" || text == "warn")
            return LogLevel::Warning;
        if (text == "error")
            return LogLevel::Error;
        return LogLevel::Debug;
    }

    // Konsol satırı: "komut {json}" veya "komut anahtar=değer anahtar=değer"
    bool ParseConsoleLine(const std::string &line, std::string &name, json &args, std::string &error)
    {
        std::istringstream stream(line);
        stream >> name;
        std::string rest;
        std::getline(stream, rest);
        size_t start = rest.find_first_not_of(' ');
        rest = start == std::string::npos ? std::string() : rest.substr(start);

        args = json::object();
        if (rest.empty())
            return true;

        if (rest.front() == '{')
        {
            try
            {
                args = json::parse(rest);
                return true;
            }
            catch (const std::exception &ex)
            {
                error = std::string("JSON okunamadı: ") + ex.what();
                return false;
            }
        }

        std::istringstream tokens(rest);
        std::string token;
        while (tokens >> token)
        {
            size_t eq = token.find('=');
            if (eq == std::string::npos || eq == 0)
            {
                error = "Parametre biçimi anahtar=değer olmalı: " + token;
                return false;
            }
            args[token.substr(0, eq)] = token.substr(eq + 1);
        }
        return true;
    }
} // namespace

ManagerApp::ManagerApp(NetworkService &network, ThreadPool &characterPool, ThreadPool &workPool, ManagerConfig config, bool serviceMode)
    : m_network(network), m_characterPool(characterPool), m_workPool(workPool), m_config(std::move(config)), m_serviceMode(serviceMode), m_players(characterPool.Context()), m_web(std::make_shared<WebSocketClient>(network.Context())), m_statusTimer(network.Context()), m_startTime(std::chrono::steady_clock::now())
{
    Logger::Instance().SetMinLevel(ParseLogLevel(m_config.logLevel));
    m_players.SetConnectTimeout(std::chrono::milliseconds(m_config.connectTimeoutMs));
    m_players.SetMaxPlayers(m_config.maxCharacters);
    m_players.SetWorkPool(&m_workPool);
    m_players.SetNavigation(&m_navigation);
    RegisterCommands();
}

ManagerApp::~ManagerApp()
{
    Stop();
}

void ManagerApp::Start()
{
    if (m_running.exchange(true))
        return;

    // Sabit oyun verisi (Data.db). Yüklenemezse Manager çalışır; eşya adları/karakter oluşturma kullanılamaz.
    {
        std::filesystem::path dataPath(m_config.dataDb);
        if (dataPath.is_relative() && !m_config.baseDir.empty())
            dataPath = std::filesystem::path(m_config.baseDir) / dataPath;
        try
        {
            std::u8string utf8 = dataPath.u8string();
            GameData::Load(std::string(utf8.begin(), utf8.end()));
            const auto dir1298 = dataPath.parent_path() / "data_1298";
            if (std::filesystem::is_directory(dir1298))
            {
                const std::u8string u1298 = dir1298.u8string();
                try
                {
                    GameData::Load1298(std::string(u1298.begin(), u1298.end()));
                }
                catch (const std::exception &ex)
                {
                    LOG_ERROR("1298 oyun verisi (data_1298) yüklenemedi: {}", ex.what());
                }
            }
        }
        catch (const std::exception &ex)
        {
            LOG_ERROR("Oyun verisi (Data.db) yüklenemedi: {}", ex.what());
        }
        std::filesystem::path bakes = m_config.bakesDir.empty() ? dataPath.parent_path() / "Bakes" : Utf8Path(m_config.bakesDir);
        if (bakes.is_relative() && !m_config.baseDir.empty())
            bakes = std::filesystem::path(m_config.baseDir) / bakes;
        const std::u8string bakesUtf8 = bakes.u8string();
        m_navigation.SetBakeDirectory(std::string(bakesUtf8.begin(), bakesUtf8.end()));
        LOG_INFO("Harita bake klasörü: {}", m_navigation.BakeDirectory());
    }

    // Pak veritabanı (SQLite). Açılamazsa Manager çalışmaya devam eder.
    if (!m_config.pakDatabase.empty())
    {
        std::filesystem::path pakPath(m_config.pakDatabase);
        if (pakPath.is_relative() && !m_config.baseDir.empty())
            pakPath = std::filesystem::path(m_config.baseDir) / pakPath;
        try
        {
            // SQLite dosya adını UTF-8 bekler.
            std::u8string utf8 = pakPath.u8string();
            m_pak.Open(std::string(utf8.begin(), utf8.end()));
        }
        catch (const std::exception &ex)
        {
            LOG_ERROR("Pak veritabanı açılamadı: {}", ex.what());
        }
    }

    m_players.SetStageListener([this](PlayerCharacter &player, PlayerStage oldStage, PlayerStage newStage)
                               { SendEvent("player.stage", {
                                                               {"name", player.GetName()},
                                                               {"from", ToString(oldStage)},
                                                               {"to", ToString(newStage)},
                                                           }); });

    // Info ve üzeri loglar Web yöneticisine de iletilir.
    Logger::Instance().SetSink([this](LogLevel level, const std::string &message)
                               {
        if (level >= LogLevel::Info)
        {
            SendToWeb({
                {"type", "log"},
                {"level", ToString(level)},
                {"message", message},
                {"time", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()},
            });
        } });

    WebSocketClient::Handlers handlers;
    handlers.onOpen = [this]
    { OnWebOpen(); };
    handlers.onMessage = [this](const std::string &text)
    { OnWebMessage(text); };
    handlers.onClose = [this](const std::string &reason, bool wasOpen)
    { OnWebClose(reason, wasOpen); };
    m_web->SetHandlers(std::move(handlers));
    m_web->SetReconnectDelay(std::chrono::milliseconds(m_config.reconnectDelayMs));

    std::string separator = m_config.webUrl.find('?') == std::string::npos ? "?" : "&";
    std::string url = m_config.webUrl + separator + "key=" + UrlEncode(m_config.webKey) + "&name=" + UrlEncode(m_config.managerName);

    std::string error;
    if (!m_web->Start(url, &error))
        LOG_ERROR("Web bağlantısı başlatılamadı: {}", error);
    else
        LOG_INFO("Web yöneticisine bağlanılıyor: {}", m_config.webUrl);

    ScheduleStatus();
}

void ManagerApp::Stop()
{
    if (!m_running.exchange(false))
        return;

    Logger::Instance().SetSink(nullptr);
    m_players.SetStageListener(nullptr);
    m_statusTimer.cancel();
    m_players.DisconnectAll();
    m_web->Stop();
    m_pak.Close();
}

void ManagerApp::RequestShutdown()
{
    {
        std::lock_guard lock(m_shutdownMutex);
        if (m_shutdownRequested)
            return;
        m_shutdownRequested = true;
    }
    LOG_INFO("Kapanma istendi");
    m_shutdownCv.notify_all();
}

void ManagerApp::Run()
{
    if (m_serviceMode)
    {
        LOG_INFO("Servis modunda çalışıyor (konsol komutları kapalı)");
    }
    else
    {
        // Konsol okuma ayrı thread'de; getline engellese bile kapanma beklenmez.
        std::thread([this]
                    { ConsoleLoop(); })
            .detach();
    }

    std::unique_lock lock(m_shutdownMutex);
    m_shutdownCv.wait(lock, [this]
                      { return m_shutdownRequested; });
}

void ManagerApp::ConsoleLoop()
{
    LOG_INFO("Komut listesi için 'help', çıkmak için 'quit' yazın.");

    std::string line;
    while (m_running && std::getline(std::cin, line))
    {
        if (line.empty())
            continue;
        if (line == "quit" || line == "exit")
            break;

        if (line == "help")
        {
            for (const auto &command : m_commands.Describe())
            {
                std::string args;
                for (const auto &arg : command["args"])
                    args += std::format(" {}={}", arg["name"].get<std::string>(), arg["required"].get<bool>() ? "<gerekli>" : "[opsiyonel]");
                std::cout << "  " << command["name"].get<std::string>() << args << "\n      " << command["description"].get<std::string>() << "\n";
            }
            std::cout << "  Örnek: player.login name=test host=127.0.0.1 port=15100\n";
            continue;
        }

        std::string name;
        std::string error;
        json args;
        if (!ParseConsoleLine(line, name, args, error))
        {
            LOG_WARN("{}", error);
            continue;
        }

        try
        {
            json result = m_commands.Execute(name, args);
            std::cout << result.dump(2) << std::endl;
        }
        catch (const CommandError &ex)
        {
            LOG_WARN("{}", ex.what());
        }
    }
    RequestShutdown();
}

void ManagerApp::SendEvent(const std::string &event, json data)
{
    SendToWeb({{"type", "event"}, {"event", event}, {"data", std::move(data)}});
}

json ManagerApp::BuildStatus() const
{
    auto uptime = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - m_startTime).count();
    return {
        {"name", m_config.managerName},
        {"version", kVersion},
        {"uptime", uptime},
        {"maxCharacters", m_players.GetMaxPlayers()},
        {"gameData", {{"loaded", GameData::Get().loaded}, {"items", GameData::Get().itemBasics.size()}}},
        {"process", ProcessStats::Sample()},
        {"threadPools", json::array({m_characterPool.StatsJson(), m_workPool.StatsJson()})},
        {"players", m_players.ToJson()},
    };
}

// ------------------------------------------------------------------------------------------------
// Komutlar
// ------------------------------------------------------------------------------------------------

void ManagerApp::RegisterCommands()
{
    auto findPlayer = [this](const json &args)
    {
        std::string name = RequireString(args, "name");
        auto player = m_players.Find(name);
        if (!player)
            throw CommandError("Oyuncu bulunamadı: " + name);
        return player;
    };

    m_commands.Register("ping", "Bağlantı testi", {}, [](const json &)
                        { return json("pong"); });

    m_commands.Register("status", "Manager ve oyuncu durumunu döndürür", {}, [this](const json &)
                        { return BuildStatus(); });

    m_commands.Register("player.list", "Oyuncu listesini döndürür", {}, [this](const json &)
                        { return m_players.ToJson(); });

    m_commands.Register("player.add", "Yeni PlayerCharacter oluşturur",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [this](const json &args)
                        {
                            std::string error;
                            auto player = m_players.Add(RequireString(args, "name"), &error);
                            if (!player)
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.remove", "Oyuncuyu bağlantılarını kapatarak siler",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [this](const json &args)
                        {
                            std::string name = RequireString(args, "name");
                            if (!m_players.Remove(name))
                                throw CommandError("Oyuncu bulunamadı: " + name);
                            return json(true);
                        });

    m_commands.Register("player.start", "Otomatik giriş: lobi -> sunucu listesi -> oyun girişi -> karakter seçimi -> oyun",
                        {
                            {"name", "string", true, "Oyuncu adı"},
                            {"loginHost", "string", false, "Login (lobi) IP (yoksa manager_config loginHost)"},
                            {"loginPort", "number", false, "Lobi portu (yoksa manager_config; 0 = 15100-15115 taranır)"},
                            {"gameHost", "string", false, "Sabit Game IP (gameHostMode=fixed ise)"},
                            {"gamePort", "number", false, "Oyun sunucusu portu (yoksa manager_config gamePort)"},
                            {"account", "string", true, "Oyun hesabı"},
                            {"password", "string", true, "Oyun hesabı şifresi"},
                            {"hwid", "string", false, "HWID (X3 aktifse zorunlu)"},
                            {"protocol", "string", false, "Protokol profili: usko_modern | ko_1298"},
                            {"clientVersion", "number", false, "İstemci sürümü (0 = kontrol yok)"},
                            {"gameHostMode", "string", false, "from_lobby | fixed"},
                            {"transport", "object", false, "{mode:tcp|ws_resume_v1|ws_raw,wsBaseUrl,wsOrigin,spoofForwardedFor,spoofRealIp}"},
                            {"crypto", "object", false, "{lobby,game,privateKeyHex,publicKeyHex,compressHeader}"},
                            {"auth", "object", false, "{passwordMode,autoKickOnline}"},
                            {"x3Enabled", "boolean", false, "X3 modülü aktif mi"},
                            {"captchaEnabled", "boolean", false, "Captcha modülü aktif mi"},
                            {"otpEnabled", "boolean", false, "OTP modülü aktif mi"},
                            {"serverName", "string", false, "Hesaba kayıtlı sunucu (yoksa liste gösterilip seçim beklenir)"},
                            {"channelName", "string", false, "Hesaba kayıtlı kanal"},
                            {"characterName", "string", false, "Hesaba kayıtlı karakter (yoksa liste gösterilip seçim beklenir)"},
                            {"zone", "number", false, "Bölge zorlaması (yoksa karakterin bölgesi)"},
                            {"heartbeat", "number", false, "Kalp atışı aralığı, sn (varsayılan 10)"},
                            {"proxy", "object", false, "{type,host,port,username,password}"},
                            {"x3Host", "string", false, "X3 sunucusu IP (yoksa manager_config)"},
                            {"x3Port", "number", false, "X3 sunucusu portu"},
                            {"x3Version", "number", false, "X3 protokol sürümü"},
                            {"captchaHost", "string", false, "Captcha OCR sunucusu IP (yoksa captcha gelince giriş durur)"},
                            {"captchaPort", "number", false, "Captcha OCR sunucusu portu"},
                        },
                        [this, findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            LoginSettings settings;
                            try
                            {
                                settings.protocol = ProtocolConfig::FromArgs(args);
                            }
                            catch (const std::exception &ex)
                            {
                                throw CommandError(ex.what());
                            }
                            settings.loginHost = OptionalString(args, "loginHost", m_config.loginHost);
                            settings.loginPort = static_cast<uint16_t>(std::clamp(m_config.loginPort, 0, 65535));
                            settings.gamePort = static_cast<uint16_t>(std::clamp(m_config.gamePort, 1, 65535));
                            if (args.contains("loginPort") && !args["loginPort"].is_null())
                            {
                                int64_t lp = RequireInt(args, "loginPort");
                                if (lp < 0 || lp > 65535)
                                    throw CommandError("'loginPort' 0-65535 olmalı");
                                settings.loginPort = static_cast<uint16_t>(lp);
                            }
                            if (args.contains("gamePort") && !args["gamePort"].is_null())
                                settings.gamePort = RequirePort(args, "gamePort");
                            settings.account = RequireString(args, "account");
                            settings.password = RequireString(args, "password");
                            settings.hwid = settings.protocol.x3Enabled
                                                ? RequireString(args, "hwid")
                                                : OptionalString(args, "hwid", "");
                            settings.serverName = OptionalString(args, "serverName", "");
                            settings.channelName = OptionalString(args, "channelName", "");
                            settings.characterName = OptionalString(args, "characterName", "");
                            if (args.contains("zone") && !args["zone"].is_null())
                            {
                                int64_t zone = RequireInt(args, "zone");
                                if (zone < 0 || zone > 32767)
                                    throw CommandError("'zone' 0-32767 olmalı");
                                settings.zoneOverride = static_cast<uint16_t>(zone);
                            }
                            if (args.contains("relog") && args["relog"].is_boolean())
                                settings.relog = args["relog"].get<bool>();
                            if (args.contains("heartbeat") && !args["heartbeat"].is_null())
                            {
                                int64_t seconds = RequireInt(args, "heartbeat");
                                if (seconds < 1 || seconds > 600)
                                    throw CommandError("'heartbeat' 1-600 sn olmalı");
                                settings.heartbeat = std::chrono::seconds(seconds);
                            }
                            settings.proxy = ParseProxy(args);
                            if (settings.protocol.x3Enabled)
                            {
                                settings.x3.host = OptionalString(args, "x3Host", m_config.x3Host);
                                settings.x3.port = args.contains("x3Port") && !args["x3Port"].is_null() ? RequirePort(args, "x3Port") : static_cast<uint16_t>(m_config.x3Port);
                                settings.x3.version = args.contains("x3Version") && args["x3Version"].is_number_integer()
                                                          ? args["x3Version"].get<int32_t>()
                                                          : m_config.x3Version;
                            }
                            if (settings.protocol.captchaEnabled)
                            {
                                settings.captchaHost = OptionalString(args, "captchaHost", "");
                                if (!settings.captchaHost.empty())
                                    settings.captchaPort = RequirePort(args, "captchaPort");
                            }

                            std::string error;
                            if (!player->StartLogin(std::move(settings), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("server.probe", "Sunucu Login/Game slotlarına test bağlantısı atar ve temel paket el sıkışmasını değerlendirir",
                        {{"loginHost", "string", true, "Login IP"},
                         {"loginPort", "number", false, "Login port (0 = 15100-15115 tara)"},
                         {"gameHost", "string", false, "Game IP (boşsa lobi F5 listesinden alınır)"},
                         {"gamePort", "number", false, "Game port (varsayılan 15001)"},
                         {"testGame", "boolean", false, "Game slotu da test edilsin mi (varsayılan true)"},
                         {"timeoutMs", "number", false, "Zaman aşımı, ms (varsayılan 5000)"},
                         {"protocol", "string", false, "Protokol profili: usko_modern | ko_1298"},
                         {"clientVersion", "number", false, "İstemci sürümü"},
                         {"transport", "object", false, "{mode:tcp|ws_resume_v1|ws_raw,wsBaseUrl,wsOrigin,spoofForwardedFor,spoofRealIp}"},
                         {"crypto", "object", false, "{lobby,game,privateKeyHex,publicKeyHex,compressHeader}"},
                         {"proxy", "object", false, "{type,host,port,username,password}"}},
                        [this](const json &args)
                        {
                            ServerProbeRequest req;
                            req.loginHost = RequireString(args, "loginHost");
                            if (args.contains("loginPort") && !args["loginPort"].is_null())
                            {
                                int64_t lp = RequireInt(args, "loginPort");
                                if (lp < 0 || lp > 65535)
                                    throw CommandError("'loginPort' 0-65535 olmalı");
                                req.loginPort = static_cast<uint16_t>(lp);
                            }
                            req.gameHost = OptionalString(args, "gameHost", "");
                            if (args.contains("gamePort") && !args["gamePort"].is_null())
                                req.gamePort = RequirePort(args, "gamePort");
                            if (args.contains("testGame") && args["testGame"].is_boolean())
                                req.testGame = args["testGame"].get<bool>();
                            if (args.contains("timeoutMs") && args["timeoutMs"].is_number_integer())
                            {
                                int64_t ms = std::clamp<int64_t>(args["timeoutMs"].get<int64_t>(), 1000, 12000);
                                req.timeout = std::chrono::milliseconds(ms);
                            }
                            try
                            {
                                req.protocol = ProtocolConfig::FromArgs(args);
                            }
                            catch (const std::exception &ex)
                            {
                                throw CommandError(ex.what());
                            }
                            req.proxy = ParseProxy(args);
                            return RunServerProbe(m_network.Context(), req);
                        });

    m_commands.Register("player.selectServer", "Sunucu seçimi bekleyen girişte listeden sunucu/kanal seçer",
                        {{"name", "string", true, "Oyuncu adı"}, {"index", "number", true, "choices.servers içindeki index"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->ChooseServer(static_cast<int>(RequireInt(args, "index")), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.selectCharacter", "Karakter seçimi bekleyen girişte listeden karakter seçer",
                        {{"name", "string", true, "Oyuncu adı"}, {"slot", "number", true, "choices.characters içindeki slot"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->ChooseCharacter(static_cast<int>(RequireInt(args, "slot")), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.otp", "OTP isteyen girişte 6 haneli kodu gönderir",
                        {{"name", "string", true, "Oyuncu adı"}, {"code", "string", true, "6 haneli kod"}}, [findPlayer](const json &args)
                        {
            auto player = findPlayer(args);
            std::string error;
            if (!player->SubmitOtp(RequireString(args, "code"), &error))
                throw CommandError(error);
            return player->ToJson(); });

    m_commands.Register("player.back", "Ulus / karakter seçiminden sunucu listesine döner (oyun bağlantısı kapanır)",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->BackToServerSelect(&error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.selectNation", "Ulusu olmayan hesapta ulus seçer (1 Karus, 2 El Morad)",
                        {{"name", "string", true, "Oyuncu adı"}, {"nation", "number", true, "1 Karus, 2 El Morad"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->ChooseNation(static_cast<int>(RequireInt(args, "nation")), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.createCharacter", "Karakter seçimindeki boş slota karakter oluşturur",
                        {{"name", "string", true, "Oyuncu adı"},
                         {"character", "object", true, "{slot, name, race, classId, face, hair, attributes[5]}"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            auto it = args.find("character");
                            if (it == args.end() || !it->is_object())
                                throw CommandError("'character' nesnesi gerekli");
                            std::string error;
                            if (!player->CreateCharacter(*it, &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.login", "1. aşama: Login sunucusuna bağlanır",
                        {{"name", "string", true, "Oyuncu adı"}, {"host", "string", true, "Login IP"}, {"port", "number", true, "Login port"}, {"proxy", "object", false, "{type,host,port,username,password}"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->ConnectLogin(RequireString(args, "host"), RequirePort(args, "port"), ParseProxy(args), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.game", "2. aşama: Game sunucusuna bağlanır (Login onayı gerekir)",
                        {{"name", "string", true, "Oyuncu adı"}, {"host", "string", true, "Game IP"}, {"port", "number", true, "Game port"}, {"proxy", "object", false, "{type,host,port,username,password}"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->ConnectGame(RequireString(args, "host"), RequirePort(args, "port"), ParseProxy(args), &error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("navigation.blocks", "Geçilmez alanlar (harita başına dikdörtgenler; rotalar bu alanlardan geçmez)",
                        {{"blocks", "object", true, "{\"<bake anahtarı>\": [[x1, z1, x2, z2], ...]}"}},
                        [this](const json &args)
                        {
                            m_navigation.SetBlocks(args.at("blocks"));
                            return json{{"maps", args.at("blocks").size()}};
                        });

    m_commands.Register("player.disconnect", "Oyuncunun tüm bağlantılarını kapatır",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            player->Disconnect();
                            return player->ToJson();
                        });

    m_commands.Register("player.relog", "Oyundaki karakterin bağlantısını kesip aynı sunucu / karaktere yeniden girer",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string error;
                            if (!player->Relog(&error))
                                throw CommandError(error);
                            return player->ToJson();
                        });

    m_commands.Register("player.send", "Login veya Game soketine hex paket gönderir (ilk byte opcode; çerçeve otomatik eklenir)",
                        {{"name", "string", true, "Oyuncu adı"}, {"channel", "string", true, "login | game"}, {"hex", "string", true, "Örn: 01 0A 00 (opcode 01, veri 0A 00)"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            std::string channel = RequireString(args, "channel");
                            std::vector<uint8_t> bytes;
                            if (!Packet::FromHex(RequireString(args, "hex"), bytes) || bytes.empty())
                                throw CommandError("Geçersiz hex verisi");

                            // İlk byte opcode, kalanı veri
                            Packet packet = Packet::FromWire(bytes.data(), bytes.size());
                            if (channel == "game" && packet.GetOpcode() == WIZ_LOGIN)
                                throw CommandError("WIZ_LOGIN elle gönderilemez; X3 onaylı HWID ile giriş için player.start kullanın");
                            bool sent = false;
                            if (channel == "login")
                                sent = player->SendLogin(packet);
                            else if (channel == "game")
                                sent = player->SendGame(packet);
                            else
                                throw CommandError("channel 'login' veya 'game' olmalı");

                            if (!sent)
                                throw CommandError(channel + " soketi bağlı değil");
                            return json({{"sent", packet.WireSize()}});
                        });

    m_commands.Register("log.level", "Log seviyesini değiştirir",
                        {{"level", "string", true, "debug | info | warning | error"}},
                        [](const json &args)
                        {
                            std::string level = RequireString(args, "level");
                            Logger::Instance().SetMinLevel(ParseLogLevel(level));
                            return json(level);
                        });

    m_commands.Register("player.details", "Karakterin tüm oyun verisini (envanter, banka, ekipman) döndürür",
                        {{"name", "string", true, "Oyuncu adı"}},
                        [findPlayer](const json &args)
                        {
                            return findPlayer(args)->DetailsJson();
                        });

    m_commands.Register("player.action", "Oyundaki karaktere eylem uygular (player.actions listesindeki adlar)",
                        {{"name", "string", true, "Oyuncu adı"}, {"action", "string", true, "Eylem adı (ör. target.select)"}, {"args", "object", false, "Eylem argümanları (ör. {\"id\": 12345})"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            json actionArgs = args.value("args", json::object());
                            if (actionArgs.is_string()) // Web formundan metin olarak gelebilir
                                actionArgs = actionArgs.get<std::string>().empty() ? json::object() : json::parse(actionArgs.get<std::string>());
                            try
                            {
                                return player->ExecuteAction(RequireString(args, "action"), actionArgs);
                            }
                            catch (const json::exception &ex)
                            {
                                throw CommandError(std::string("Geçersiz argüman: ") + ex.what());
                            }
                            catch (const std::runtime_error &ex)
                            {
                                throw CommandError(ex.what());
                            }
                        });

    m_commands.Register("player.actions", "Oyun içi eylemlerin listesi", {}, [](const json &)
                        { return PlayerCharacter::DescribeActions(); });

    m_commands.Register("player.world", "Karakterin dünya ayrıntısı (konum, hedef, çevredeki NPC ve oyuncular)",
                        {{"name", "string", true, "Oyuncu adı"}}, [findPlayer](const json &args)
                        {
            try
            {
                return findPlayer(args)->WorldJson();
            }
            catch (const std::runtime_error& ex)
            {
                throw CommandError(ex.what());
            } });

    m_commands.Register("player.setInfo", "Karakter verisini elle ayarlar (test / harici kaynak)",
                        {{"name", "string", true, "Oyuncu adı"}, {"info", "object", true, "CharacterInfo alanları (JSON)"}},
                        [findPlayer](const json &args)
                        {
                            auto player = findPlayer(args);
                            auto it = args.find("info");
                            if (it == args.end() || !it->is_object())
                                throw CommandError("'info' bir nesne olmalı");
                            player->UpdateInfo([&](CharacterInfo &info)
                                               { info.ApplyJson(*it); });
                            return player->ToJson();
                        });

    m_commands.Register("manager.setMaxCharacters", "Aynı anda yüklenebilecek karakter sayısını değiştirir (0: sınırsız)",
                        {{"value", "number", true, "Karakter sayısı"}},
                        [this](const json &args)
                        {
                            int64_t value = RequireInt(args, "value");
                            if (value < 0 || value > 100000)
                                throw CommandError("Karakter sayısı 0-100000 arasında olmalı");
                            m_players.SetMaxPlayers(static_cast<int>(value));
                            return json(value);
                        });

    m_commands.Register("manager.shutdown", "Manager'ı düzgün şekilde kapatır", {}, [this](const json &)
                        {
        // Yanıtın gönderilebilmesi için kapanma kısa bir gecikmeyle tetiklenir.
        auto timer = std::make_shared<asio::steady_timer>(m_network.Context(), std::chrono::milliseconds(300));
        timer->async_wait([this, timer](const asio::error_code&) { RequestShutdown(); });
        return json(true); });

    m_commands.Register("pak.info", "Pak (SQLite) veritabanı bilgisi", {}, [this](const json &)
                        { return m_pak.Info(); });
}

// ------------------------------------------------------------------------------------------------
// Web bağlantısı
// ------------------------------------------------------------------------------------------------

void ManagerApp::OnWebOpen()
{
    LOG_INFO("Web yöneticisine bağlanıldı");

    std::string machine;
    try
    {
        machine = asio::ip::host_name();
    }
    catch (...)
    {
    }

    SendToWeb({
        {"type", "hello"},
        {"name", m_config.managerName},
        {"version", kVersion},
        {"pid", GET_PID()},
        {"machine", machine},
        {"exePath", ProcessStats::ExecutablePath()},
        {"serviceMode", m_serviceMode},
        {"maxCharacters", m_players.GetMaxPlayers()},
        {"commands", m_commands.Describe()},
    });
    SendToWeb({{"type", "status"}, {"data", BuildStatus()}});
}

void ManagerApp::OnWebMessage(const std::string &text)
{
    json message;
    try
    {
        message = json::parse(text);
    }
    catch (const std::exception &ex)
    {
        LOG_WARN("Web'den geçersiz JSON alındı: {}", ex.what());
        return;
    }

    std::string type = message.value("type", "");
    if (type != "command")
    {
        LOG_DEBUG("Web'den bilinmeyen mesaj tipi: {}", type);
        return;
    }

    json id = message.value("id", json());
    std::string name = message.value("name", "");
    json args = message.value("args", json::object());

    json response = {{"type", "response"}, {"id", id}};
    try
    {
        LOG_DEBUG("Web komutu: {} {}", name, RedactSecrets(args).dump());
        response["ok"] = true;
        response["data"] = m_commands.Execute(name, args);
    }
    catch (const CommandError &ex)
    {
        response["ok"] = false;
        response["error"] = ex.what();
    }
    SendToWeb(response);
}

void ManagerApp::OnWebClose(const std::string &reason, bool wasOpen)
{
    if (wasOpen)
        LOG_WARN("Web bağlantısı koptu: {}", reason);
    else
        LOG_DEBUG("Web bağlantısı kurulamadı: {} ({} ms sonra tekrar denenecek)", reason, m_config.reconnectDelayMs);
}

void ManagerApp::SendToWeb(const json &message)
{
    if (m_web->IsOpen())
        m_web->SendText(message.dump(-1, ' ', false, json::error_handler_t::replace));
}

void ManagerApp::ScheduleStatus()
{
    m_statusTimer.expires_after(std::chrono::milliseconds(m_config.statusIntervalMs));
    m_statusTimer.async_wait([this](const asio::error_code &ec)
                             {
        if (ec || !m_running)
            return;
        SendToWeb({{"type", "status"}, {"data", BuildStatus()}});
        ScheduleStatus(); });
}
