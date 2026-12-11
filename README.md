# KOWebClient

Knight Online clientless yönetim sistemi. C++20 tabanlı **Manager** istemcisi ile Node.js tabanlı **Web** yönetim panelinden oluşur.

## Mimari Genel Bakış

- **`Manager/` (C++20 / Win32):** Oyun bağlantısı, karakter otomasyonu, navigasyon ve paket işlemlerini yürüten `Manager.exe` uygulaması. Web paneline WebSocket (`/ws/manager`) üzerinden bağlanır. Tüm üçüncü parti kütüphaneler (`asio`, `nlohmann/json`, `sqlite3`) `Manager/ThirdParty/` altında projeye dahildir; harici C++ paket yöneticisi gerekmez.
- **`Web/` (Node.js):** Tarayıcı arayüzünü (`public/`), REST API'yi (`/api/...`) ve WebSocket uçlarını (`/ws/ui`, `/ws/manager`) sunan yönetim paneli. Verileri Node.js'in yerleşik `node:sqlite` modülü ile tek bir SQLite dosyasında (`Web/data/ko_manager.sqlite`) saklar ve `Manager.exe` süreçlerini yönetir.
- **`Data.db`:** Proje kökünde yer alan, oyun verisi/harita ve `Manager.exe` için gereken salt okunur SQLite veritabanıdır (Git'te takip edilmez, yerel olarak yerleştirilmelidir).
- **`data_1298/` & `Web/public/levelbakes/`:** Oyun veri tabloları ve harita navigasyon/bake dosyaları.

---

## Gereksinimler (Build ve Çalıştırma Araçları)

| Bileşen | Gereksinim | Açıklama |
| --- | --- | --- |
| **İşletim Sistemi** | Windows 10 / 11 | `Manager.exe` Win32 (x86) olarak derlenir; süreç yönetimi Windows'a özgüdür. |
| **C++ Derleyici** | Visual Studio 2022 veya Build Tools for Visual Studio 2022 | **"Desktop development with C++"** iş yükü, **MSVC v143** araç takımı ve **Windows 10/11 SDK** kurulu olmalıdır. |
| **Node.js** | **22.13 veya üzeri** (LTS önerilir) | Yerleşik `node:sqlite` desteği için 22.13+ zorunludur (`npm` ile birlikte gelir). |
| **Python 3** *(Opsiyonel)* | Python 3.x | Yalnızca `Web/tools/` altındaki harita bake ve tablo senkronizasyon betiklerini çalıştırmak için gerekir. |

---

## Dizin Yapısı

```text
KOWebClient/
├── Data.db                     # Sabit oyun verisi (yerel olarak eklenmeli)
├── data_1298/                  # 1298 JSON oyun tabloları
├── Manager/                    # C++20 Visual Studio çözümü
│   ├── Manager.sln
│   ├── build.bat               # Release | Win32 otomatik derleme betiği
│   ├── clean.bat               # Derleme çıktılarını temizleme betiği
│   ├── ThirdParty/             # Gömülü asio, nlohmann/json, sqlite
│   └── Manager/                # Kaynak kodlar ve proje dosyaları
└── Web/                        # Node.js yönetim paneli
    ├── server.js               # Ana HTTP + WebSocket sunucusu
    ├── config.json             # Panel ve manager yapılandırması
    ├── service-servers.json    # Yardımcı servis adresleri (x3, captcha)
    ├── kurulum.bat             # Gereksinim denetimi ve npm kurulumu
    ├── start.bat               # Paneli başlatma (otomatik yeniden başlatmalı)
    ├── open-firewall.bat       # Windows Güvenlik Duvarı port açma
    ├── clean.bat               # node_modules, build önbelleği ve log temizliği
    ├── lib/                    # Sunucu modülleri
    ├── public/                 # Web arayüzü, ikonlar ve levelbakes
    └── tools/                  # check-deps.js, Python araçları ve usque
```

---

## Kurulum ve Build Adımları

### 1. `Data.db` Dosyasını Yerleştirin

Oyun veritabanı dosyası olan `Data.db`'yi proje kök dizinine yerleştirin:

```text
KOWebClient/Data.db
```

> Farklı bir konum kullanmak isterseniz `Web/config.json` içindeki `managers.dataDb` alanını güncelleyebilirsiniz.

### 2. `Manager` (C++) Build Alın

#### Yöntem A — Betik ile (Önerilen)

`Manager\build.bat` betiği `vswhere.exe` üzerinden Visual Studio'yu otomatik bulur ve `Manager.sln` çözümünü **Release | Win32 (x86)** olarak derler:

```bat
cd Manager
build.bat
```

Otomasyon/betik ortamında bekleme (`pause`) olmadan çalıştırmak için:

```bat
Manager\build.bat /nopause
```

#### Yöntem B — Visual Studio IDE ile

1. `Manager\Manager.sln` dosyasını Visual Studio 2022 ile açın.
2. Üst araç çubuğundan **`Release`** ve **`Win32`** (x86) seçin.
3. **Build → Build Solution** (`Ctrl+Shift+B`) ile derleyin.

#### Build Çıktısı

Derleme başarılı olduğunda çalıştırılabilir dosya şu yolda oluşur:

```text
Manager\Bin\Win32\Release\Manager.exe
```

### 3. `Web` Paneli Kurulumunu Yapın

`Web\kurulum.bat` dosyasını çalıştırın:

```bat
cd Web
kurulum.bat
```

Bu betik sırasıyla:
1. Node.js sürümünün `22.13+` olduğunu doğrular (yoksa `winget` ile kurulum önerir).
2. `node tools\check-deps.js` ile `node:sqlite`, `npm` paketleri (`ws`), `Data.db` ve `Manager.exe` yollarını kontrol eder.
3. Eksik paket varsa `npm install --omit=dev --no-audit --no-fund` komutunu çalıştırır.

Manuel kurulum yapmak isterseniz:

```bat
cd Web
npm install --omit=dev
node tools\check-deps.js
```

---

## Yapılandırma

### `Web/config.json`

Panel ayarları `Web/config.json` dosyasından okunur:

```json
{
  "host": "0.0.0.0",
  "port": 8080,
  "managerKey": "change-me",
  "database": {
    "filename": "data/ko_manager.sqlite"
  },
  "managers": {
    "sourceExe": "../Manager/Bin/Win32/Release/Manager.exe",
    "dataDir": "managers"
  },
  "proxyTestUrl": "https://www.google.com.tr",
  "commandTimeoutMs": 15000,
  "logHistory": 500
}
```

- **`host` / `port`:** Web panelinin dinleyeceği adres ve port (varsayılan `0.0.0.0:8080`).
- **`managerKey`:** `Manager.exe` ile `/ws/manager` arasındaki kimlik doğrulama anahtarı. **Ağ/sunucu ortamında mutlaka değiştirin.**
- **`database.filename`:** Panel SQLite veritabanı yolu (ilk açılışta otomatik oluşturulur).
- **`managers.sourceExe`:** `Manager.exe` kaynak yolu.
- **`managers.dataDb` / `managers.bakesDir`:** Opsiyonel; belirtilmezse varsayılan olarak `../Data.db` ve `public/levelbakes` kullanılır.

Aşağıdaki ortam değişkenleri `config.json` değerlerinin üzerine yazar:
- `HOST`, `PORT`, `MANAGER_KEY`, `DB_FILENAME`, `MANAGERS_DATA_DIR`

### `Web/service-servers.json`

Harici yardımcı servislerin (X3 ve Captcha) adres ve portları burada tanımlanır:

```json
{
  "x3": { "host": "127.0.0.1", "port": 49000 },
  "captcha": { "host": "127.0.0.1", "port": 3000 }
}
```

### `Manager/Manager/manager_config.json`

Web paneli tarafından başlatılan Manager süreçleri ayarlarını otomatik olarak bellek üzerinden (`KO_MANAGER_CONFIG`) alır. Bu dosya yalnızca `Manager.exe`'yi Web panelinden bağımsız/manuel çalıştırmak istediğinizde kullanılır.

---

## Build Sonrası Çalıştırma ve Kullanım Süreci

### 1. Web Panelini Başlatma

`Web\start.bat` dosyasını çalıştırın:

```bat
cd Web
start.bat
```

- Başlatma sırasında gereksinimler sessizce kontrol edilir (`kurulum.bat /quiet`).
- İlk açılışta `Web/data/ko_manager.sqlite` veritabanı ve tablolar otomatik oluşturulur.
- Sunucu beklenmedik şekilde kapanırsa `start.bat` 3 saniye sonra otomatik yeniden başlatır (çıkmak için `Ctrl+C`).
- Tek seferlik doğrudan çalıştırmak için `cd Web && node server.js` komutunu kullanabilirsiniz.

### 2. Panele Erişim

Tarayıcınızdan şu adresi açın:

```text
http://127.0.0.1:8080
```

Panel hesap/giriş ekranı olmadan doğrudan açılır.

### 3. Ağ / Dış Erişim İçin Güvenlik Duvarı (Opsiyonel)

Panele başka bir bilgisayardan erişecekseniz `Web\open-firewall.bat` dosyasını **Yönetici olarak (Run as administrator)** çalıştırın.

> `Web/config.json` içindeki `port` değerini değiştirdiyseniz `open-firewall.bat` dosyasındaki `set PORT=8080` satırını da aynı portla güncelleyin.

### 4. Manager Süreçlerini Başlatma ve Yönetme

1. Web panelinde **Managers** sayfasına gidin ve yeni bir Manager kaydı oluşturun / başlatın.
2. Web sunucusu `Manager.exe`'yi SHA-256 imzasıyla `Web/managers/builds/` altına kopyalar ve süreci bağımsız (`detached`, `--service`) olarak başlatır.
3. Web paneli yeniden başlatılsa bile çalışan `Manager.exe` süreçleri kapanmaz; panel açıldığında PID üzerinden mevcut süreçleri yeniden sahiplenir.
4. Ardından panel üzerinden sunucu, proxy, hesap, karakter, grup ve şablon yapılandırmalarını yönetebilirsiniz.

### 5. Yeni Build Aldıktan Sonra Güncelleme Akışı

C++ tarafında değişiklik yaptığınızda çalışan süreçleri elle kapatmanıza gerek yoktur:

1. `Manager\build.bat` ile yeni `Manager.exe` derleyin.
2. Web paneli yeni derlemenin farklı SHA-256 değerini algılar ve çalışan eski süreçleri etkilemeden `Web/managers/builds/` altına kopyalar.
3. Paneldeki **Managers** ekranından ilgili süreç için **Güncelle** işlemini tetikleyerek yeni derlemeye geçiş yapın.

---

## Temizlik (Clean)

Derleme çıktıları veya önbellekleri temizlemek için hazır betikleri kullanabilirsiniz:

- **Manager temizliği:**
  ```bat
  Manager\clean.bat
  ```
  `Bin`, `Obj`, `.vs`, `Debug`/`Release`/`x64`/`Win32` klasörlerini ve `*.user` dosyalarını siler. Kaynak kodlara ve `ThirdParty/` klasörüne dokunmaz.

- **Web temizliği:**
  ```bat
  Web\clean.bat
  ```
  `node_modules`, `managers\builds`, `clanmarks`, log ve `.tmp` dosyalarını siler. `config.json`, `service-servers.json` ve `data/` (SQLite veritabanı) korunur.

---

## Sık Karşılaşılan Sorunlar

- **`[ERROR] MSBuild.exe not found`:** Visual Studio Installer üzerinden **"Desktop development with C++"** iş yükünü (MSVC v143 + Windows SDK) kurun.
- **`Node.js ... eski; 22.13 veya üstü gerekli` / `node:sqlite yok`:** Node.js **22.13+** sürümünü kurun ve yeni bir terminal açıp tekrar deneyin.
- **`Data.db bulunamadı` uyarısı:** `Data.db` dosyasının proje kökünde (`KOWebClient/Data.db`) veya `Web/config.json` içindeki `managers.dataDb` yolunda olduğundan emin olun.
- **`Manager.exe bulunamadı` uyarısı:** `Manager\build.bat` ile `Release | Win32` derlemesi alın.
- **Panele başka cihazdan erişilemiyor:** `Web/config.json` içinde `"host": "0.0.0.0"` olduğunu doğrulayın ve `Web\open-firewall.bat` dosyasını yönetici olarak çalıştırın.
