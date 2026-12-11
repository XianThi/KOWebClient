#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

class SqliteError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// SQLite bağlantısı için ince RAII sarmalayıcı. Hata durumunda SqliteError fırlatır.
// Thread-safe: tüm erişimler Lock() ile alınan kilit altında yapılmalıdır (Execute/Transaction kendisi kilitler).
class SqliteDatabase
{
public:
    class Statement
    {
    public:
        Statement(sqlite3* db, const std::string& sql);
        ~Statement();
        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;
        Statement(Statement&& other) noexcept;

        // Parametreler 1'den başlar.
        Statement& Bind(int index, std::nullptr_t);
        Statement& Bind(int index, int64_t value);
        Statement& Bind(int index, int value) { return Bind(index, static_cast<int64_t>(value)); }
        Statement& Bind(int index, double value);
        Statement& Bind(int index, const std::string& value);
        Statement& Bind(int index, const char* value) { return Bind(index, std::string(value)); }
        Statement& Bind(int index, const std::vector<uint8_t>& blob);

        // Satır varsa true; tamamlandıysa false.
        bool Step();
        void Reset();

        int ColumnCount() const;
        std::string ColumnName(int column) const;
        bool IsNull(int column) const;
        int64_t GetInt(int column) const;
        double GetDouble(int column) const;
        std::string GetText(int column) const;
        std::vector<uint8_t> GetBlob(int column) const;

    private:
        void Check(int rc) const;

        sqlite3* m_db = nullptr;
        sqlite3_stmt* m_stmt = nullptr;
    };

    struct Migration
    {
        int version;
        const char* description;
        const char* sql;
    };

    SqliteDatabase() = default;
    ~SqliteDatabase();
    SqliteDatabase(const SqliteDatabase&) = delete;
    SqliteDatabase& operator=(const SqliteDatabase&) = delete;

    // readOnly: dosya oluşturulmaz/değiştirilmez (birden çok süreç aynı dosyayı paylaşabilir).
    void Open(const std::string& path, bool readOnly = false);
    void Close();
    bool IsOpen() const { return m_db != nullptr; }
    const std::string& GetPath() const { return m_path; }

    std::unique_lock<std::recursive_mutex> Lock() { return std::unique_lock(m_mutex); }

    void Execute(const std::string& sql);
    Statement Prepare(const std::string& sql);
    bool TableExists(const std::string& table);
    bool ColumnExists(const std::string& table, const std::string& column);
    int64_t LastInsertId() const;
    int Changes() const;

    // Hata fırlatılırsa geri alınır.
    void Transaction(const std::function<void()>& work);

    // PRAGMA user_version'a göre eksik migration'ları sırayla uygular.
    int GetSchemaVersion();
    void Migrate(const std::vector<Migration>& migrations);

    std::vector<std::string> ListTables();

private:
    sqlite3* m_db = nullptr;
    std::string m_path;
    std::recursive_mutex m_mutex;
};
