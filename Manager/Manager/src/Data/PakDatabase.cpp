#include "Data/PakDatabase.h"
#include "Core/Logger.h"

#include <filesystem>

namespace
{
// Şema geçmişi. Sürüm numaraları artan olmalı; uygulanmış bir migration sonradan değiştirilmemeli.
const std::vector<SqliteDatabase::Migration> kMigrations = {
    {1, "pak_settings tablosu",
     "CREATE TABLE pak_settings ("
     "  key        TEXT PRIMARY KEY NOT NULL,"
     "  value      TEXT NOT NULL,"
     "  updated_at INTEGER NOT NULL DEFAULT (strftime('%s','now'))"
     ");"},
};
} // namespace

void PakDatabase::Open(const std::string& path)
{
    m_db.Open(path);
    m_db.Migrate(kMigrations);
    LOG_INFO("Pak veritabanı açıldı: {} (şema v{})", path, m_db.GetSchemaVersion());
}

std::optional<std::string> PakDatabase::GetSetting(const std::string& key)
{
    auto lock = m_db.Lock();
    auto stmt = m_db.Prepare("SELECT value FROM pak_settings WHERE key = ?;");
    stmt.Bind(1, key);
    if (stmt.Step())
        return stmt.GetText(0);
    return std::nullopt;
}

void PakDatabase::SetSetting(const std::string& key, const std::string& value)
{
    auto lock = m_db.Lock();
    auto stmt = m_db.Prepare(
        "INSERT INTO pak_settings (key, value, updated_at) VALUES (?, ?, strftime('%s','now')) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at;");
    stmt.Bind(1, key).Bind(2, value);
    stmt.Step();
}

nlohmann::json PakDatabase::Info()
{
    if (!m_db.IsOpen())
        return {{"open", false}};

    std::error_code ec;
    auto size = std::filesystem::file_size(m_db.GetPath(), ec);
    return {
        {"open", true},
        {"path", m_db.GetPath()},
        {"schemaVersion", m_db.GetSchemaVersion()},
        {"sizeBytes", ec ? 0 : size},
        {"tables", m_db.ListTables()},
    };
}
