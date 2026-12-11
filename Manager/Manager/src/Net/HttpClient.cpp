#include "Net/HttpClient.h"
#include "Core/SystemErrorText.h"

#include <stdexcept>

#include <windows.h>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")

// HINTERNET'i kapsamdan çıkınca kapatır.
class WinHttpHandle
{
public:
    explicit WinHttpHandle(HINTERNET handle) : m_handle(handle) {}
    ~WinHttpHandle()
    {
        if (m_handle)
            WinHttpCloseHandle(m_handle);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return m_handle; }

private:
    HINTERNET m_handle;
};

static std::wstring Widen(const std::string& text)
{
    if (text.empty())
        return {};
    int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

static std::string Narrow(const std::wstring& text)
{
    if (text.empty())
        return {};
    int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string narrow(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(), count, nullptr, nullptr);
    return narrow;
}

static std::string LastWinHttpError(const char* operation)
{
    const DWORD code = GetLastError();
    return std::string(operation) + " başarısız (hata " + std::to_string(code) + ": " + SystemErrorText(code, "winhttp.dll") + ")";
}

// ------------------------------------------------------------------------------------------------

HttpRequest HttpRequest::Get(std::string url)
{
    HttpRequest request;
    request.url = std::move(url);
    return request;
}

HttpRequest HttpRequest::PostJson(std::string url, const nlohmann::json& body)
{
    HttpRequest request;
    request.method = "POST";
    request.url = std::move(url);
    request.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json"}};
    request.body = body.dump();
    return request;
}

HttpRequest HttpRequest::PostBinary(std::string url, std::string bytes, std::string contentType)
{
    HttpRequest request;
    request.method = "POST";
    request.url = std::move(url);
    request.headers = {{"Content-Type", std::move(contentType)}};
    request.body = std::move(bytes);
    return request;
}

nlohmann::json HttpResponse::Json() const
{
    try
    {
        return nlohmann::json::parse(body);
    }
    catch (const std::exception& ex)
    {
        throw std::runtime_error(std::string("HTTP yanıtı geçerli JSON değil: ") + ex.what());
    }
}

// ------------------------------------------------------------------------------------------------

HttpResponse HttpClient::Send(const HttpRequest& request)
{
    HttpResponse response;
    auto fail = [&response](std::string error) {
        response.status = 0;
        response.error = std::move(error);
        return response;
    };

    // ---- URL
    std::wstring url = Widen(request.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    if (url.empty() || !WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts))
        return fail("Geçersiz URL: " + request.url);
    if (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)
        return fail("Yalnızca http/https desteklenir: " + request.url);

    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty())
        path = L"/";

    // ---- Oturum / bağlantı / istek
    WinHttpHandle session(WinHttpOpen(L"KOManager/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session)
        return fail(LastWinHttpError("WinHttpOpen"));

    const int timeout = static_cast<int>(request.timeout.count());
    if (!WinHttpSetTimeouts(session, timeout, timeout, timeout, timeout))
        return fail(LastWinHttpError("WinHttpSetTimeouts"));

    WinHttpHandle connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if (!connection)
        return fail(LastWinHttpError("WinHttpConnect"));

    const std::wstring method = Widen(request.method);
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle handle(WinHttpOpenRequest(connection, method.c_str(), path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!handle)
        return fail(LastWinHttpError("WinHttpOpenRequest"));

    if (!request.followRedirects)
    {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
            return fail(LastWinHttpError("WinHttpSetOption"));
    }

    std::wstring headers;
    for (const auto& [name, value] : request.headers)
        headers += Widen(name) + L": " + Widen(value) + L"\r\n";

    const DWORD bodySize = static_cast<DWORD>(request.body.size());
    if (!WinHttpSendRequest(handle,
            headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1),
            bodySize ? const_cast<char*>(request.body.data()) : WINHTTP_NO_REQUEST_DATA, bodySize, bodySize, 0))
        return fail(LastWinHttpError("WinHttpSendRequest"));
    if (!WinHttpReceiveResponse(handle, nullptr))
        return fail(LastWinHttpError("WinHttpReceiveResponse"));

    // ---- Yanıt
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
        return fail(LastWinHttpError("WinHttpQueryHeaders"));
    response.status = static_cast<int>(status);

    wchar_t contentType[256];
    DWORD contentTypeSize = sizeof(contentType);
    if (WinHttpQueryHeaders(handle, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
            contentType, &contentTypeSize, WINHTTP_NO_HEADER_INDEX))
        response.contentType = Narrow(std::wstring(contentType, contentTypeSize / sizeof(wchar_t)));

    char buffer[8192];
    for (;;)
    {
        DWORD read = 0;
        if (!WinHttpReadData(handle, buffer, sizeof(buffer), &read))
            return fail(LastWinHttpError("WinHttpReadData"));
        if (!read)
            break;
        if (response.body.size() + read > request.maxResponseBytes)
            return fail("HTTP yanıtı çok büyük (sınır " + std::to_string(request.maxResponseBytes) + " bayt)");
        response.body.append(buffer, read);
    }
    return response;
}

static asio::thread_pool& HttpPool()
{
    static asio::thread_pool pool(2);
    return pool;
}

static std::atomic<ThreadPool*> g_httpWorkPool{nullptr};

void HttpClient::SetWorkPool(ThreadPool* pool)
{
    g_httpWorkPool = pool;
}

void HttpClient::SendAsync(HttpRequest request, Callback done, std::optional<Strand> strand)
{
    std::string label = "HTTP " + request.method + " " + request.url;
    auto task = [request = std::move(request), done = std::move(done), strand]() mutable {
        HttpResponse response;
        try
        {
            response = Send(request);
        }
        catch (const std::exception& ex)
        {
            response.error = ex.what();
        }
        if (!done)
            return;
        if (strand)
            asio::post(*strand, [done = std::move(done), response = std::move(response)]() mutable { done(std::move(response)); });
        else
            done(std::move(response));
    };

    if (ThreadPool* pool = g_httpWorkPool)
    {
        // std::function kopyalanabilir ister; taşınan işi shared_ptr içinde tut
        pool->Post(std::move(label), [task = std::make_shared<decltype(task)>(std::move(task))] { (*task)(); });
    }
    else
    {
        asio::post(HttpPool(), std::move(task));
    }
}
