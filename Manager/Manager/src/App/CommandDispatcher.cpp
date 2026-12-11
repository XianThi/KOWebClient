#include "App/CommandDispatcher.h"

#include <format>

void CommandDispatcher::Register(const std::string& name, const std::string& description, std::vector<ArgInfo> args, Handler handler)
{
    std::lock_guard lock(m_mutex);
    m_commands[name] = Entry{description, std::move(args), std::move(handler)};
}

nlohmann::json CommandDispatcher::Execute(const std::string& name, const nlohmann::json& args) const
{
    Handler handler;
    {
        std::lock_guard lock(m_mutex);
        auto it = m_commands.find(name);
        if (it == m_commands.end())
            throw CommandError("Bilinmeyen komut: " + name);
        handler = it->second.handler;
    }

    try
    {
        return handler(args.is_object() ? args : nlohmann::json::object());
    }
    catch (const CommandError&)
    {
        throw;
    }
    catch (const std::exception& ex)
    {
        throw CommandError(std::format("'{}' komutu başarısız: {}", name, ex.what()));
    }
}

nlohmann::json CommandDispatcher::Describe() const
{
    std::lock_guard lock(m_mutex);
    nlohmann::json list = nlohmann::json::array();
    for (const auto& [name, entry] : m_commands)
    {
        nlohmann::json args = nlohmann::json::array();
        for (const auto& arg : entry.args)
            args.push_back({{"name", arg.name}, {"type", arg.type}, {"required", arg.required}, {"hint", arg.hint}});
        list.push_back({{"name", name}, {"description", entry.description}, {"args", args}});
    }
    return list;
}

std::string RequireString(const nlohmann::json& args, const char* key)
{
    auto it = args.find(key);
    if (it == args.end() || !it->is_string() || it->get<std::string>().empty())
        throw CommandError(std::format("'{}' parametresi gerekli (metin)", key));
    return it->get<std::string>();
}

int64_t RequireInt(const nlohmann::json& args, const char* key)
{
    auto it = args.find(key);
    if (it != args.end())
    {
        if (it->is_number_integer())
            return it->get<int64_t>();
        if (it->is_string())
        {
            try
            {
                size_t used = 0;
                int64_t value = std::stoll(it->get<std::string>(), &used);
                if (used == it->get<std::string>().size())
                    return value;
            }
            catch (...)
            {
            }
        }
    }
    throw CommandError(std::format("'{}' parametresi gerekli (sayı)", key));
}

std::string OptionalString(const nlohmann::json& args, const char* key, const std::string& fallback)
{
    auto it = args.find(key);
    return (it != args.end() && it->is_string() && !it->get<std::string>().empty()) ? it->get<std::string>() : fallback;
}
