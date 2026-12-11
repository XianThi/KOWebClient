#pragma once

#include <nlohmann/json.hpp>

// Mevcut sürecin kaynak kullanımı (Web'deki Manager süreç yönetimi sayfası için).
// CPU yüzdesi iki örnek arasındaki farktan hesaplanır ve tüm çekirdeklere göre normalize edilir (0-100).
class ProcessStats
{
public:
    static nlohmann::json Sample();
    static std::string ExecutablePath();
};
