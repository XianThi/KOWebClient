#pragma once

#include "Data/SqliteDatabase.h"

#include <optional>
#include <string>

#include <nlohmann/json.hpp>

// Manager'ın yerel "pak" veritabanı (SQLite). Yalnız Manager'a özel verileri saklar.
// Yeni tablo eklemek için PakDatabase.cpp içindeki kMigrations listesine yeni sürüm ekleyin
// (mevcut migration'ları değiştirmeyin; eski veritabanları sırayla güncellenir).
class PakDatabase
{
public:
    void Open(const std::string& path);
    void Close() { m_db.Close(); }
    bool IsOpen() const { return m_db.IsOpen(); }

    SqliteDatabase& Raw() { return m_db; }

    // Basit anahtar/değer ayarları (pak_settings tablosu)
    std::optional<std::string> GetSetting(const std::string& key);
    void SetSetting(const std::string& key, const std::string& value);

    nlohmann::json Info();

private:
    SqliteDatabase m_db;
};
