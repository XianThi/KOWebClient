#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Komut işleyicileri bu hatayı fırlatarak kullanıcıya anlamlı mesaj döndürür.
class CommandError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// İsimle çağrılan komutlar. Hem Web yöneticisi hem konsol aynı komutları kullanır.
class CommandDispatcher
{
public:
    using Handler = std::function<nlohmann::json(const nlohmann::json& args)>;

    struct ArgInfo
    {
        std::string name;
        std::string type;   // string | number | boolean
        bool required = true;
        std::string hint;
    };

    void Register(const std::string& name, const std::string& description, std::vector<ArgInfo> args, Handler handler);
    // Bilinmeyen komut veya işleyici hatasında CommandError fırlatır.
    nlohmann::json Execute(const std::string& name, const nlohmann::json& args) const;
    nlohmann::json Describe() const;

private:
    struct Entry
    {
        std::string description;
        std::vector<ArgInfo> args;
        Handler handler;
    };

    mutable std::mutex m_mutex;
    std::map<std::string, Entry> m_commands;
};

// Argüman okuma yardımcıları
std::string RequireString(const nlohmann::json& args, const char* key);
int64_t RequireInt(const nlohmann::json& args, const char* key);
std::string OptionalString(const nlohmann::json& args, const char* key, const std::string& fallback);
