#include "App/ManagerApp.h"
#include "Core/Config.h"
#include "Core/Logger.h"
#include "Core/ThreadPool.h"
#include "Net/HttpClient.h"
#include "Net/NetworkService.h"

#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

namespace
{
std::filesystem::path ExecutableDirectory()
{
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        return std::filesystem::path(buffer).parent_path();
#endif
    return std::filesystem::current_path();
}
} // namespace

namespace
{
ManagerApp* g_app = nullptr;

#ifdef _WIN32
// Ctrl+C, pencere kapatma, oturum kapatma: düzgün kapanma.
BOOL WINAPI ConsoleHandler(DWORD event)
{
    if (g_app)
    {
        g_app->RequestShutdown();
        if (event == CTRL_CLOSE_EVENT || event == CTRL_LOGOFF_EVENT || event == CTRL_SHUTDOWN_EVENT)
            Sleep(3000); // Windows bu olaylarda dönüşten sonra süreci sonlandırır.
        return TRUE;
    }
    return FALSE;
}
#endif
} // namespace

// Kullanım: Manager.exe [ayar_dosyası] [--service]
//   --service : konsoldan komut okumaz; Web panelinden başlatılan süreçler bu modda çalışır.
// Web paneli ayarları KO_MANAGER_CONFIG ortam değişkeniyle verir; bu durumda ayar dosyası okunmaz/yazılmaz
// ve panel ile tüm iletişim WebSocket üzerinden yürür.
int main(int argc, char* argv[])
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleTitleW(L"KO Manager");
    // Zamanlayıcı çözünürlüğü 1 ms: varsayılan 15,6 ms'de 20 / 50 ms'lik operasyon beklemeleri 31 / 62 ms'ye uzar
    timeBeginPeriod(1);
#endif

    bool serviceMode = false;
    std::filesystem::path configPath = ExecutableDirectory() / "manager_config.json";
    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];
        if (arg == "--service")
            serviceMode = true;
        else
            configPath = std::filesystem::path(arg);
    }
    configPath = std::filesystem::absolute(configPath);

    ManagerConfig config;
    if (auto fromEnvironment = ManagerConfig::FromEnvironment())
    {
        config = std::move(*fromEnvironment);
        config.baseDir = std::filesystem::current_path().string();
        LOG_INFO("KO Manager v{} - {} (ayarlar web panelinden)", ManagerApp::kVersion, config.managerName);
    }
    else
    {
        config = ManagerConfig::Load(configPath.string());
        config.baseDir = configPath.parent_path().string();
        LOG_INFO("KO Manager v{} - {} ({})", ManagerApp::kVersion, config.managerName, configPath.string());
    }

    NetworkService network(config.networkThreads);
    network.Start();

    // Karakterler web köprüsünden ayrı havuzda çalışır; biri takılırsa ne diğer karakterler ne de panel bağlantısı bekler.
    ThreadPool characterPool("Karakter", config.characterThreads);
    ThreadPool workPool("İş", config.workerThreads);
    characterPool.SetStallThreshold(std::chrono::milliseconds(config.stallWarningMs));
    workPool.SetStallThreshold(std::chrono::milliseconds(config.stallWarningMs * 5));
    characterPool.Start();
    workPool.Start();
    HttpClient::SetWorkPool(&workPool);

    ManagerApp app(network, characterPool, workPool, config, serviceMode);
    g_app = &app;
#ifdef _WIN32
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);
#endif
    app.Start();
    app.Run();
    app.Stop();
    g_app = nullptr;

    // Bekleyen handler'lar app'e erişebileceği için io thread'leri app yok edilmeden önce durdurulur.
    HttpClient::SetWorkPool(nullptr);
    characterPool.Stop();
    workPool.Stop();
    network.Stop();
    return 0;
}
