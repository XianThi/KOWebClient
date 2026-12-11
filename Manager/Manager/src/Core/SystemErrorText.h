#pragma once

#include <string>
#include <system_error>

// Windows sistem hatalarının metni. error_code::message() ANSI (cp1254) döndürür;
// bu fonksiyon metni UTF-16'dan UTF-8'e çevirir, log ve JSON'da bozulmaz.
std::string SystemErrorText(const std::error_code& error);
// GetLastError() / WinHTTP gibi doğrudan Windows hata kodları için. module: mesaj tablosu olan DLL (ör. winhttp.dll)
std::string SystemErrorText(unsigned long code, const char* module = nullptr);
