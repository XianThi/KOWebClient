#include "Core/SystemErrorText.h"
#include "Net/AsioCommon.h"

#include <windows.h>

std::string SystemErrorText(unsigned long code, const char* module)
{
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE source = module ? GetModuleHandleA(module) : nullptr;
    if (source)
        flags |= FORMAT_MESSAGE_FROM_HMODULE;

    wchar_t* text = nullptr;
    const DWORD length = FormatMessageW(flags, source, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::string out;
    if (length && text)
    {
        const int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        if (size > 0)
        {
            out.resize(static_cast<size_t>(size));
            WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), size, nullptr, nullptr);
        }
        while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ' || out.back() == '.'))
            out.pop_back();
    }
    if (text)
        LocalFree(text);
    return out.empty() ? "Windows hatası " + std::to_string(code) : out;
}

std::string SystemErrorText(const std::error_code& error)
{
    // Standalone Asio'nun ayrı bir system kategorisi vardır; ikisi de Windows hata numarası taşır.
    if (error.category() == std::system_category() || error.category() == asio::system_category())
        return SystemErrorText(static_cast<unsigned long>(error.value()));
    return error.message();
}
