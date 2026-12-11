#include "Net/ServerProbe.h"
#include "Core/SystemErrorText.h"
#include "Game/LoginPackets.h"
#include "Net/GamePacketCodec.h"
#include "Net/TcpConnection.h"

#include <chrono>
#include <future>
#include <memory>

using nlohmann::json;

namespace
{
struct ProbeStepResult
{
    bool ok = false;
    int64_t elapsedMs = 0;
    std::string host;
    uint16_t port = 0;
    std::string detail;
    std::string error;
    std::vector<ServerEntry> servers;
    int16_t serverVersion = 0;
    bool hasServerVersion = false;
    std::string cryptoSummary;
    std::string publicKeyHex;
};

ProbeStepResult ProbeLoginSingle(asio::io_context& io, const std::string& host, uint16_t port,
    const ProtocolConfig& proto, const ProxyConfig& proxy, std::chrono::milliseconds timeout)
{
    ProbeStepResult out;
    out.host = host;
    out.port = port;

    auto start = std::chrono::steady_clock::now();
    auto strand = asio::make_strand(io);
    auto promise = std::make_shared<std::promise<ProbeStepResult>>();
    auto future = promise->get_future();
    auto done = std::make_shared<bool>(false);
    auto timer = std::make_shared<asio::steady_timer>(strand);

    CodecOptions opt;
    opt.compressHeaderSize = proto.compressHeader;
    opt.unpackBatch0x44 = proto.IsKo1298();
    opt.handshakeMode = proto.lobbyCrypto == LobbyCryptoMode::AesF2
        ? CodecHandshakeMode::Aes
        : CodecHandshakeMode::None;

    auto conn = std::make_shared<TcpConnection>(strand, std::make_unique<GamePacketCodec>(std::move(opt)));

    auto finish = [done, promise, timer, conn, start, host, port](ProbeStepResult r) {
        if (*done)
            return;
        *done = true;
        timer->cancel();
        conn->Close();
        r.host = host;
        r.port = port;
        r.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        promise->set_value(std::move(r));
    };

    TcpConnection::Handlers h;
    h.onConnected = [conn, proto, finish, timer, timeout]() {
        if (proto.lobbyCrypto == LobbyCryptoMode::AesF2)
        {
            conn->Send(Packet(OP_KEY_REQ));
        }
        else if (proto.IsKo1298())
        {
            conn->Send(MakeServerListRequestPacket1298());
        }
        else
        {
            ProbeStepResult r;
            r.ok = true;
            r.detail = "TCP bağlantısı başarılı (lobi kriptosu kapalı)";
            finish(std::move(r));
            return;
        }
        timer->expires_after(timeout);
        timer->async_wait([finish](const asio::error_code& ec) {
            if (ec)
                return;
            ProbeStepResult r;
            r.error = "Lobi el sıkışma yanıtı zaman aşımına uğradı";
            finish(std::move(r));
        });
    };
    h.onConnectFailed = [conn, finish](const asio::error_code& ec) {
        ProbeStepResult r;
        const std::string extra = conn->LastErrorText();
        r.error = extra.empty() ? ("Bağlantı kurulamadı: " + SystemErrorText(ec)) : extra;
        finish(std::move(r));
    };
    h.onPacket = [proto, finish](Packet& packet) {
        ProbeStepResult r;
        try
        {
            if (proto.lobbyCrypto == LobbyCryptoMode::AesF2 && packet.GetOpcode() == OP_KEY_REQ)
            {
                const uint8 keyLen = packet.size() > 0 ? packet.contents()[0] : 0;
                r.ok = true;
                r.detail = keyLen ? ("OP_KEY_REQ (F2) AES anahtarı alındı (" + std::to_string(keyLen) + " bayt)")
                                  : "OP_KEY_REQ (F2) yanıtı alındı (şifresiz)";
                finish(std::move(r));
                return;
            }
            if (proto.IsKo1298() && packet.GetOpcode() == OP_SERVER_LIST)
            {
                r.servers = ParseServerList1298(packet);
                r.ok = true;
                r.detail = "LS_SERVERLIST (0xF5) alındı (" + std::to_string(r.servers.size()) + " sunucu)";
                finish(std::move(r));
                return;
            }
            r.ok = true;
            r.detail = std::format("Paket alındı (opcode 0x{:02X}, {} bayt)", packet.GetOpcode(), packet.size());
            finish(std::move(r));
        }
        catch (const std::exception& ex)
        {
            r.error = std::string("Lobi paketi çözümlenemedi: ") + ex.what();
            finish(std::move(r));
        }
    };
    h.onDisconnected = [finish](const asio::error_code& ec) {
        ProbeStepResult r;
        r.error = "Yanıt gelmeden bağlantı kapandı: " + SystemErrorText(ec);
        finish(std::move(r));
    };

    conn->SetHandlers(std::move(h));
    conn->Connect(host, port, timeout, proxy, proto.transport);

    if (future.wait_for(timeout + std::chrono::seconds(2)) != std::future_status::ready)
    {
        asio::post(strand, [finish]() {
            ProbeStepResult r;
            r.error = "Lobi testi zaman aşımına uğradı";
            finish(std::move(r));
        });
        out.error = "Lobi testi zaman aşımına uğradı";
        return out;
    }
    return future.get();
}

ProbeStepResult ProbeGameSingle(asio::io_context& io, const std::string& host, uint16_t port,
    const ProtocolConfig& proto, const ProxyConfig& proxy, std::chrono::milliseconds timeout)
{
    ProbeStepResult out;
    out.host = host;
    out.port = port;

    auto start = std::chrono::steady_clock::now();
    auto strand = asio::make_strand(io);
    auto promise = std::make_shared<std::promise<ProbeStepResult>>();
    auto future = promise->get_future();
    auto done = std::make_shared<bool>(false);
    auto timer = std::make_shared<asio::steady_timer>(strand);

    CodecOptions opt;
    opt.compressHeaderSize = proto.compressHeader;
    opt.unpackBatch0x44 = proto.IsKo1298();
    if (proto.privateKey.size() == 8)
        opt.legacyPrivateKey = proto.privateKey;
    if (proto.publicKey.size() == 8)
        opt.staticPublicKey = proto.publicKey;
    switch (proto.gameCrypto)
    {
    case GameCryptoMode::Aes2B:      opt.handshakeMode = CodecHandshakeMode::Aes; break;
    case GameCryptoMode::JvCryption: opt.handshakeMode = CodecHandshakeMode::JvCryption; break;
    case GameCryptoMode::None:       opt.handshakeMode = CodecHandshakeMode::None; break;
    }

    auto conn = std::make_shared<TcpConnection>(strand, std::make_unique<GamePacketCodec>(std::move(opt)));

    auto finish = [done, promise, timer, conn, start, host, port](ProbeStepResult r) {
        if (*done)
            return;
        *done = true;
        timer->cancel();
        conn->Close();
        r.host = host;
        r.port = port;
        r.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        promise->set_value(std::move(r));
    };

    TcpConnection::Handlers h;
    h.onConnected = [conn, proto, finish, timer, timeout]() {
        if (proto.IsKo1298())
            conn->Send(MakeVersionCheckPacket1298());
        else
            conn->Send(MakeVersionCheckPacket());
        timer->expires_after(timeout);
        timer->async_wait([finish](const asio::error_code& ec) {
            if (ec)
                return;
            ProbeStepResult r;
            r.error = "WIZ_VERSION_CHECK (2B) yanıtı zaman aşımına uğradı";
            finish(std::move(r));
        });
    };
    h.onConnectFailed = [conn, finish](const asio::error_code& ec) {
        ProbeStepResult r;
        const std::string extra = conn->LastErrorText();
        r.error = extra.empty() ? ("Game bağlantısı kurulamadı: " + SystemErrorText(ec)) : extra;
        finish(std::move(r));
    };
    h.onPacket = [proto, finish](Packet& packet) {
        ProbeStepResult r;
        try
        {
            if (packet.GetOpcode() == WIZ_VERSION_CHECK)
            {
                if (proto.gameCrypto == GameCryptoMode::JvCryption || proto.IsKo1298())
                {
                    if (packet.size() >= 10)
                    {
                        int16 ver = 0;
                        packet >> ver;
                        Bytes pub(packet.contents() + 2, packet.contents() + 10);
                        r.hasServerVersion = true;
                        r.serverVersion = ver;
                        r.publicKeyHex = BytesToHex(pub);
                        r.cryptoSummary = "JvCryption (8B publicKey + privateKey)";
                        if (proto.clientVersion != 0 && ver != static_cast<int16>(proto.clientVersion))
                        {
                            r.ok = false;
                            r.error = std::format("Sürüm uyumsuz: ayarlanan {}, sunucu {}", proto.clientVersion, ver);
                        }
                        else
                        {
                            r.ok = true;
                            r.detail = "WIZ_VERSION_CHECK (2B) başarılı, JvCryption hazır";
                        }
                    }
                    else
                    {
                        r.error = std::format("2B yanıtı beklenenden kısa ({} bayt, JvCryption için 10 bayt gerekir)", packet.size());
                    }
                }
                else
                {
                    uint8 mode = 0, keyLen = 0;
                    int16 ver = 0;
                    if (packet.size() >= 4)
                    {
                        packet >> mode >> ver >> keyLen;
                        r.hasServerVersion = true;
                        r.serverVersion = ver;
                        r.cryptoSummary = keyLen ? ("AES-CBC (" + std::to_string(keyLen) + " bayt anahtar)") : "Şifresiz";
                        r.ok = true;
                        r.detail = "WIZ_VERSION_CHECK (2B) başarılı";
                    }
                    else
                    {
                        r.error = std::format("2B yanıtı beklenenden kısa ({} bayt)", packet.size());
                    }
                }
                finish(std::move(r));
                return;
            }
            r.ok = true;
            r.detail = std::format("Oyun paketi alındı (opcode 0x{:02X}, {} bayt)", packet.GetOpcode(), packet.size());
            finish(std::move(r));
        }
        catch (const std::exception& ex)
        {
            r.error = std::string("Oyun paketi çözümlenemedi: ") + ex.what();
            finish(std::move(r));
        }
    };
    h.onDisconnected = [finish](const asio::error_code& ec) {
        ProbeStepResult r;
        r.error = "Yanıt gelmeden oyun bağlantısı kapandı: " + SystemErrorText(ec);
        finish(std::move(r));
    };

    conn->SetHandlers(std::move(h));
    conn->Connect(host, port, timeout, proxy, proto.transport);

    if (future.wait_for(timeout + std::chrono::seconds(2)) != std::future_status::ready)
    {
        asio::post(strand, [finish]() {
            ProbeStepResult r;
            r.error = "Game testi zaman aşımına uğradı";
            finish(std::move(r));
        });
        out.error = "Game testi zaman aşımına uğradı";
        return out;
    }
    return future.get();
}
} // namespace

nlohmann::json RunServerProbe(asio::io_context& io, const ServerProbeRequest& req)
{
    ProbeStepResult loginRes;
    if (req.loginPort != 0)
    {
        loginRes = ProbeLoginSingle(io, req.loginHost, req.loginPort, req.protocol, req.proxy, req.timeout);
    }
    else
    {
        // 15100-15115 taraması (kısa zaman aşımıyla)
        const auto scanTimeout = std::min(req.timeout, std::chrono::milliseconds(1500));
        for (uint16_t port = 15100; port <= 15115; ++port)
        {
            loginRes = ProbeLoginSingle(io, req.loginHost, port, req.protocol, req.proxy, scanTimeout);
            if (loginRes.ok)
                break;
        }
        if (!loginRes.ok)
            loginRes.error = "15100-15115 aralığında yanıt veren lobi portu bulunamadı";
    }

    json serversJson = json::array();
    for (const auto& s : loginRes.servers)
    {
        serversJson.push_back({
            {"name", s.nameRaw},
            {"ip", s.publicIp},
            {"population", s.population},
        });
    }

    json result = {
        {"protocol", ToString(req.protocol.protocol)},
        {"login", {
            {"ok", loginRes.ok},
            {"host", loginRes.host},
            {"port", loginRes.port},
            {"elapsedMs", loginRes.elapsedMs},
            {"detail", loginRes.detail},
            {"error", loginRes.error},
            {"servers", serversJson},
        }},
    };

    if (req.testGame)
    {
        std::string targetGameHost = req.gameHost;
        if (targetGameHost.empty() && !loginRes.servers.empty())
            targetGameHost = loginRes.servers.front().publicIp;

        if (targetGameHost.empty())
        {
            result["game"] = {
                {"ok", false},
                {"skipped", true},
                {"host", ""},
                {"port", req.gamePort},
                {"detail", "Game IP belirtilmedi ve lobi listesinden alınamadı"},
            };
        }
        else
        {
            ProbeStepResult gameRes = ProbeGameSingle(io, targetGameHost, req.gamePort, req.protocol, req.proxy, req.timeout);
            json gameObj = {
                {"ok", gameRes.ok},
                {"skipped", false},
                {"host", gameRes.host},
                {"port", gameRes.port},
                {"elapsedMs", gameRes.elapsedMs},
                {"crypto", gameRes.cryptoSummary},
                {"publicKeyHex", gameRes.publicKeyHex},
                {"detail", gameRes.detail},
                {"error", gameRes.error},
            };
            if (gameRes.hasServerVersion)
                gameObj["serverVersion"] = gameRes.serverVersion;
            result["game"] = std::move(gameObj);
        }
    }

    return result;
}
