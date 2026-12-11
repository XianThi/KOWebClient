#include "Core/Config.h"
#include "Core/Logger.h"

#include <cstdlib>
#include <fstream>

#include <nlohmann/json.hpp>

using nlohmann::json;

namespace
{
void ApplyJson(ManagerConfig& config, const json& j)
{
    config.managerName = j.value("managerName", config.managerName);
    config.webUrl = j.value("webUrl", config.webUrl);
    config.webKey = j.value("webKey", config.webKey);
    config.networkThreads = j.value("networkThreads", config.networkThreads);
    config.characterThreads = j.value("characterThreads", config.characterThreads);
    config.workerThreads = j.value("workerThreads", config.workerThreads);
    config.stallWarningMs = j.value("stallWarningMs", config.stallWarningMs);
    config.loginHost = j.value("loginHost", config.loginHost);
    config.loginPort = j.value("loginPort", config.loginPort);
    config.gamePort = j.value("gamePort", config.gamePort);
    config.x3Host = j.value("x3Host", config.x3Host);
    config.x3Port = j.value("x3Port", config.x3Port);
    config.x3Version = j.value("x3Version", config.x3Version);
    config.statusIntervalMs = j.value("statusIntervalMs", config.statusIntervalMs);
    config.reconnectDelayMs = j.value("reconnectDelayMs", config.reconnectDelayMs);
    config.connectTimeoutMs = j.value("connectTimeoutMs", config.connectTimeoutMs);
    config.logLevel = j.value("logLevel", config.logLevel);
    config.pakDatabase = j.value("pakDatabase", config.pakDatabase);
    // Eski anahtar (dataPak) yedek olarak okunur
    config.dataDb = j.value("dataDb", j.value("dataPak", config.dataDb));
    config.bakesDir = j.value("bakesDir", config.bakesDir);
    config.maxCharacters = j.value("maxCharacters", config.maxCharacters);
}

void Clamp(ManagerConfig& config)
{
    if (config.networkThreads < 1)
        config.networkThreads = 1;
    if (config.characterThreads < 0)
        config.characterThreads = 0;
    if (config.workerThreads < 1)
        config.workerThreads = 1;
    if (config.stallWarningMs < 100)
        config.stallWarningMs = 100;
    if (config.statusIntervalMs < 100)
        config.statusIntervalMs = 100;
    if (config.maxCharacters < 0)
        config.maxCharacters = 0;
}
} // namespace

ManagerConfig ManagerConfig::Load(const std::string& path)
{
    ManagerConfig config;

    std::ifstream file(path);
    if (!file)
    {
        LOG_WARN("Ayar dosyası bulunamadı, varsayılan oluşturuluyor: {}", path);
        config.Save(path);
        return config;
    }

    try
    {
        ApplyJson(config, json::parse(file, nullptr, true, true));
    }
    catch (const std::exception& ex)
    {
        LOG_ERROR("Ayar dosyası okunamadı ({}): {}", path, ex.what());
    }
    Clamp(config);
    return config;
}

std::optional<ManagerConfig> ManagerConfig::FromEnvironment(const char* variable)
{
    std::string text;
#ifdef _WIN32
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, variable) == 0 && value)
    {
        text = value;
        std::free(value);
    }
#else
    if (const char* value = std::getenv(variable))
        text = value;
#endif
    if (text.empty())
        return std::nullopt;
    ManagerConfig config;
    try
    {
        ApplyJson(config, json::parse(text));
    }
    catch (const std::exception& ex)
    {
        LOG_ERROR("{} ortam değişkeni okunamadı: {}", variable, ex.what());
    }
    Clamp(config);
    return config;
}

bool ManagerConfig::Save(const std::string& path) const
{
    json j = {
        {"managerName", managerName},
        {"webUrl", webUrl},
        {"webKey", webKey},
        {"networkThreads", networkThreads},
        {"characterThreads", characterThreads},
        {"workerThreads", workerThreads},
        {"stallWarningMs", stallWarningMs},
        {"loginHost", loginHost},
        {"loginPort", loginPort},
        {"gamePort", gamePort},
        {"x3Host", x3Host},
        {"x3Port", x3Port},
        {"x3Version", x3Version},
        {"statusIntervalMs", statusIntervalMs},
        {"reconnectDelayMs", reconnectDelayMs},
        {"connectTimeoutMs", connectTimeoutMs},
        {"logLevel", logLevel},
        {"pakDatabase", pakDatabase},
        {"dataDb", dataDb},
        {"bakesDir", bakesDir},
        {"maxCharacters", maxCharacters},
    };

    std::ofstream file(path);
    if (!file)
        return false;
    file << j.dump(4) << '\n';
    return true;
}
