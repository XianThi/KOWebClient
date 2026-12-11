#pragma once

#include <optional>
#include <string>

struct ManagerConfig
{
    // Web yöneticisinde görünecek isim.
    std::string managerName = "Manager-01";
    // Node.js yöneticisinin WebSocket adresi (ws://host:port/ws/manager).
    std::string webUrl = "ws://127.0.0.1:8080/ws/manager";
    // Web tarafındaki config.json içindeki managerKey ile aynı olmalı.
    std::string webKey = "change-me";
    // Web köprüsü (panel bağlantısı) thread sayısı
    int networkThreads = 2;
    // Karakter havuzu thread sayısı (0: çekirdek sayısı). Bir karakter aynı anda en fazla bir thread tutar.
    int characterThreads = 0;
    // Engelleyen işler (HTTP vb.) için iş havuzu thread sayısı
    int workerThreads = 4;
    // Bir iş bu süreden uzun bir thread'i tutarsa karakter adıyla uyarı loglanır
    int stallWarningMs = 2000;
    // Oyun Login (lobi) ve Game adresleri (ManagerApp CharacterInfo varsayılanları).
    // loginPort 0: 15100-15115 taranır. Oyun sunucusunun IP'si lobinin sunucu listesinden gelir.
    std::string loginHost = "185.157.40.70";
    int loginPort = 0;
    int gamePort = 15001;
    // X3 HWID onay sunucusu (IP). Onaylanmayan HWID ile oyuna giriş yapılmaz.
    std::string x3Host = "127.0.0.1"; // Web her girişte X3 adresini gönderir (Web/service-servers.json); bu yalnız yedek
    int x3Port = 49000;
    int x3Version = 1;
    int statusIntervalMs = 1000;
    int reconnectDelayMs = 3000;
    int connectTimeoutMs = 10000;
    std::string logLevel = "debug";
    // Manager'ın yerel SQLite veritabanı (göreli yol: ayar dosyasının klasörüne göre)
    std::string pakDatabase = "pak.db";
    // Sabit oyun verisi (eşya kataloğu, karakter oluşturma, isim tabloları). Açılışta salt okunur yüklenir.
    // Göreli yol: ayar dosyasının klasörüne göre. Web paneli tam yolu verir.
    std::string dataDb = "Data.db";
    // Harita bake'leri (<klasör>/<bölge>/navigation.bin). Boşsa Data.db'nin yanındaki Bakes klasörü.
    std::string bakesDir;
    // Aynı anda yüklenebilecek karakter sayısı (0: sınırsız)
    int maxCharacters = 0;

    // Dosyaya yazılmaz: ayar dosyasının bulunduğu klasör
    std::string baseDir;

    // Dosya yoksa varsayılan ayarlarla oluşturur (elle/konsoldan çalıştırma).
    static ManagerConfig Load(const std::string& path);
    // Web panelinin başlattığı süreçler: ayarlar JSON olarak ortam değişkeninde gelir, diske dokunulmaz.
    static std::optional<ManagerConfig> FromEnvironment(const char* variable = "KO_MANAGER_CONFIG");
    bool Save(const std::string& path) const;
};
