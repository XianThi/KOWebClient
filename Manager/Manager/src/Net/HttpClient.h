#pragma once

#include "Core/ThreadPool.h"
#include "Net/AsioCommon.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

struct HttpRequest
{
    std::string method = "GET";
    std::string url;  // http://... veya https://...
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body; // ham bayt (JSON, ikili veri...)
    std::chrono::milliseconds timeout{30000};
    bool followRedirects = false; // gövde başka bir adrese taşınmasın diye varsayılan kapalı
    size_t maxResponseBytes = 4 * 1024 * 1024;

    static HttpRequest Get(std::string url);
    static HttpRequest PostJson(std::string url, const nlohmann::json& body);
    static HttpRequest PostBinary(std::string url, std::string bytes, std::string contentType = "application/octet-stream");
};

struct HttpResponse
{
    int status = 0;          // 0: istek gönderilemedi (error dolu)
    std::string body;
    std::string contentType;
    std::string error;       // ağ / WinHTTP hatası; HTTP 4xx/5xx burada değil, status'ta

    bool Ok() const { return error.empty() && status >= 200 && status < 300; }
    // Gövdeyi JSON olarak çözer; geçersizse std::runtime_error fırlatır.
    nlohmann::json Json() const;
};

// WinHTTP tabanlı HTTP istemcisi (ManagerApp PinOcr HTTP katmanından genelleştirildi).
// Send engelleyicidir; Asio iş parçacıklarını bekletmemek için SendAsync kullanın:
// istek kendi küçük iş havuzunda çalışır, sonuç verilen strand'e (yoksa havuz iş parçacığına) teslim edilir.
class HttpClient
{
public:
    HttpClient() = delete;

    using Callback = std::function<void(HttpResponse)>;

    static HttpResponse Send(const HttpRequest& request);
    static void SendAsync(HttpRequest request, Callback done, std::optional<Strand> strand = std::nullopt);

    // SendAsync'in kullanacağı iş havuzu (Manager'ın iş havuzu). nullptr: kendi 2 thread'lik havuzu.
    static void SetWorkPool(ThreadPool* pool);
};
