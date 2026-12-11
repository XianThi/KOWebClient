#include "Data/SqliteDatabase.h"
#include "Core/Logger.h"

#include <sqlite3.h>

#include <format>

// ------------------------------------------------------------------------------------------------
// Statement
// ------------------------------------------------------------------------------------------------

SqliteDatabase::Statement::Statement(sqlite3* db, const std::string& sql)
    : m_db(db)
{
    int rc = sqlite3_prepare_v2(db, sql.c_str(), static_cast<int>(sql.size()), &m_stmt, nullptr);
    if (rc != SQLITE_OK)
        throw SqliteError(std::format("SQL hazırlanamadı: {} ({})", sqlite3_errmsg(db), sql));
}

SqliteDatabase::Statement::~Statement()
{
    if (m_stmt)
        sqlite3_finalize(m_stmt);
}

SqliteDatabase::Statement::Statement(Statement&& other) noexcept
    : m_db(other.m_db)
    , m_stmt(other.m_stmt)
{
    other.m_stmt = nullptr;
}

void SqliteDatabase::Statement::Check(int rc) const
{
    if (rc != SQLITE_OK)
        throw SqliteError(std::format("SQLite hatası: {}", sqlite3_errmsg(m_db)));
}

SqliteDatabase::Statement& SqliteDatabase::Statement::Bind(int index, std::nullptr_t)
{
    Check(sqlite3_bind_null(m_stmt, index));
    return *this;
}

SqliteDatabase::Statement& SqliteDatabase::Statement::Bind(int index, int64_t value)
{
    Check(sqlite3_bind_int64(m_stmt, index, value));
    return *this;
}

SqliteDatabase::Statement& SqliteDatabase::Statement::Bind(int index, double value)
{
    Check(sqlite3_bind_double(m_stmt, index, value));
    return *this;
}

SqliteDatabase::Statement& SqliteDatabase::Statement::Bind(int index, const std::string& value)
{
    Check(sqlite3_bind_text(m_stmt, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT));
    return *this;
}

SqliteDatabase::Statement& SqliteDatabase::Statement::Bind(int index, const std::vector<uint8_t>& blob)
{
    Check(sqlite3_bind_blob(m_stmt, index, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT));
    return *this;
}

bool SqliteDatabase::Statement::Step()
{
    int rc = sqlite3_step(m_stmt);
    if (rc == SQLITE_ROW)
        return true;
    if (rc == SQLITE_DONE)
        return false;
    throw SqliteError(std::format("SQL çalıştırılamadı: {}", sqlite3_errmsg(m_db)));
}

void SqliteDatabase::Statement::Reset()
{
    sqlite3_reset(m_stmt);
    sqlite3_clear_bindings(m_stmt);
}

int SqliteDatabase::Statement::ColumnCount() const { return sqlite3_column_count(m_stmt); }
std::string SqliteDatabase::Statement::ColumnName(int column) const { return sqlite3_column_name(m_stmt, column); }
bool SqliteDatabase::Statement::IsNull(int column) const { return sqlite3_column_type(m_stmt, column) == SQLITE_NULL; }
int64_t SqliteDatabase::Statement::GetInt(int column) const { return sqlite3_column_int64(m_stmt, column); }
double SqliteDatabase::Statement::GetDouble(int column) const { return sqlite3_column_double(m_stmt, column); }

std::string SqliteDatabase::Statement::GetText(int column) const
{
    auto text = reinterpret_cast<const char*>(sqlite3_column_text(m_stmt, column));
    return text ? std::string(text, static_cast<size_t>(sqlite3_column_bytes(m_stmt, column))) : std::string();
}

std::vector<uint8_t> SqliteDatabase::Statement::GetBlob(int column) const
{
    auto data = static_cast<const uint8_t*>(sqlite3_column_blob(m_stmt, column));
    int size = sqlite3_column_bytes(m_stmt, column);
    return data ? std::vector<uint8_t>(data, data + size) : std::vector<uint8_t>();
}

// ------------------------------------------------------------------------------------------------
// SqliteDatabase
// ------------------------------------------------------------------------------------------------

SqliteDatabase::~SqliteDatabase()
{
    Close();
}

void SqliteDatabase::Open(const std::string& path, bool readOnly)
{
    auto lock = Lock();
    Close();

    int flags = (readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE) | SQLITE_OPEN_FULLMUTEX;
    int rc = sqlite3_open_v2(path.c_str(), &m_db, flags, nullptr);
    if (rc != SQLITE_OK)
    {
        std::string message = m_db ? sqlite3_errmsg(m_db) : "bellek yetersiz";
        Close();
        throw SqliteError(std::format("SQLite açılamadı ({}): {}", path, message));
    }
    m_path = path;

    sqlite3_busy_timeout(m_db, 5000);
    if (readOnly)
        return;
    Execute("PRAGMA journal_mode = WAL;");
    Execute("PRAGMA synchronous = NORMAL;");
    Execute("PRAGMA foreign_keys = ON;");
}

void SqliteDatabase::Close()
{
    auto lock = Lock();
    if (m_db)
    {
        sqlite3_close_v2(m_db);
        m_db = nullptr;
    }
}

void SqliteDatabase::Execute(const std::string& sql)
{
    auto lock = Lock();
    char* error = nullptr;
    if (sqlite3_exec(m_db, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK)
    {
        std::string message = error ? error : "bilinmeyen hata";
        sqlite3_free(error);
        throw SqliteError(std::format("SQL çalıştırılamadı: {}", message));
    }
}

SqliteDatabase::Statement SqliteDatabase::Prepare(const std::string& sql)
{
    return Statement(m_db, sql);
}

int64_t SqliteDatabase::LastInsertId() const { return sqlite3_last_insert_rowid(m_db); }
int SqliteDatabase::Changes() const { return sqlite3_changes(m_db); }

void SqliteDatabase::Transaction(const std::function<void()>& work)
{
    auto lock = Lock();
    Execute("BEGIN IMMEDIATE;");
    try
    {
        work();
        Execute("COMMIT;");
    }
    catch (...)
    {
        try
        {
            Execute("ROLLBACK;");
        }
        catch (...)
        {
        }
        throw;
    }
}

int SqliteDatabase::GetSchemaVersion()
{
    auto lock = Lock();
    auto stmt = Prepare("PRAGMA user_version;");
    return stmt.Step() ? static_cast<int>(stmt.GetInt(0)) : 0;
}

void SqliteDatabase::Migrate(const std::vector<Migration>& migrations)
{
    auto lock = Lock();
    int current = GetSchemaVersion();
    for (const auto& migration : migrations)
    {
        if (migration.version <= current)
            continue;

        Transaction([&] {
            Execute(migration.sql);
            Execute(std::format("PRAGMA user_version = {};", migration.version));
        });
        LOG_INFO("Pak veritabanı şema v{} uygulandı: {}", migration.version, migration.description);
        current = migration.version;
    }
}

std::vector<std::string> SqliteDatabase::ListTables()
{
    auto lock = Lock();
    std::vector<std::string> tables;
    auto stmt = Prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name;");
    while (stmt.Step())
        tables.push_back(stmt.GetText(0));
    return tables;
}

bool SqliteDatabase::TableExists(const std::string& table)
{
    auto stmt = Prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?;");
    stmt.Bind(1, table);
    return stmt.Step();
}

bool SqliteDatabase::ColumnExists(const std::string& table, const std::string& column)
{
    auto stmt = Prepare("SELECT name FROM pragma_table_info(?);");
    stmt.Bind(1, table);
    while (stmt.Step())
        if (stmt.GetText(0) == column)
            return true;
    return false;
}
