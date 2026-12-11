#pragma once

#include "Game/ProtocolProfile.h"
#include "Net/AsioCommon.h"
#include "Net/ProxyConfig.h"

#include <chrono>
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

struct ServerProbeRequest
{
    std::string loginHost;
    uint16_t loginPort = 0;  // 0: 15100-15115 tarama
    std::string gameHost;
    uint16_t gamePort = 15001;
    bool testGame = true;
    std::chrono::milliseconds timeout{5000};
    ProtocolConfig protocol = ProtocolConfig::UskoModern();
    ProxyConfig proxy;
};

// Sunucu Login ve (isteğe bağlı) Game slotlarına gerçek TCP bağlantısı açıp
// seçili protokol profiline göre temel paket el sıkışmasını (F2/F5 ve 2B) değerlendirir.
// Engelleyici çağrıdır; CommandDispatcher iş parçacığından güvenle çağrılabilir.
nlohmann::json RunServerProbe(asio::io_context& io, const ServerProbeRequest& req);
