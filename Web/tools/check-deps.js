'use strict';

// Kurulum denetimi (kurulum.bat çağırır). Çıkış kodu: 0 hazır, 2 npm install gerekli, 1 giderilemeyen sorun.
//   - Node.js sürümü ve yerleşik SQLite (node:sqlite) desteği
//   - package.json bağımlılıklarının node_modules'ta kurulu ve sürüme uygun olması
//   - Uyarı: Data.db ve Manager.exe yolları (config.json)

const fs = require('fs');
const path = require('path');

const WEB = path.join(__dirname, '..');
let needInstall = false;
let fatal = false;

const ok = (text) => console.log(`  [tamam] ${text}`);
const warn = (text) => console.log(`  [uyarı] ${text}`);
const fail = (text) => { console.log(`  [HATA]  ${text}`); fatal = true; };

// ---- Node.js ve SQLite
const [major, minor] = process.versions.node.split('.').map(Number);
if (major > 22 || (major === 22 && minor >= 13)) ok(`Node.js ${process.versions.node}`);
else fail(`Node.js ${process.versions.node} eski; 22.13 veya üstü gerekli (yerleşik SQLite için)`);
try {
  const emit = process.emitWarning;
  process.emitWarning = () => {};
  require('node:sqlite');
  process.emitWarning = emit;
  ok('SQLite (node:sqlite) kullanılabilir');
} catch {
  fail('Bu Node.js sürümünde node:sqlite yok; Node.js 22.13 veya üstünü kurun');
}

// ---- Bağımlılıklar
const pkg = JSON.parse(fs.readFileSync(path.join(WEB, 'package.json'), 'utf8'));
// Basit sürüm denetimi: ^x.y.z -> ana sürüm eşit, kurulu >= istenen
function satisfies(installed, range) {
  const want = String(range).replace(/^[\^~>=\s]+/, '').split('.').map(Number);
  const have = String(installed).split('.').map((n) => parseInt(n, 10));
  if (String(range).startsWith('^') && have[0] !== want[0]) return false;
  for (let i = 0; i < 3; i++) {
    if ((have[i] || 0) > (want[i] || 0)) return true;
    if ((have[i] || 0) < (want[i] || 0)) return false;
  }
  return true;
}
for (const [name, range] of Object.entries(pkg.dependencies || {})) {
  const file = path.join(WEB, 'node_modules', name, 'package.json');
  if (!fs.existsSync(file)) {
    warn(`${name} kurulu değil (${range})`);
    needInstall = true;
    continue;
  }
  const version = JSON.parse(fs.readFileSync(file, 'utf8')).version;
  if (!satisfies(version, range)) {
    warn(`${name} ${version} kurulu, ${range} gerekli`);
    needInstall = true;
    continue;
  }
  try {
    require(path.join(WEB, 'node_modules', name));
    ok(`${name} ${version}`);
  } catch (err) {
    warn(`${name} yüklenemedi: ${err.message}`);
    needInstall = true;
  }
}

// ---- Yollar (yalnızca uyarı: panel bunlar olmadan da açılır)
let config = {};
try { config = JSON.parse(fs.readFileSync(path.join(WEB, 'config.json'), 'utf8')); } catch { /* varsayılanlar */ }
const managers = config.managers || {};
const dataDb = path.resolve(WEB, managers.dataDb || managers.dataPak || '../Data.db');
const sourceExe = path.resolve(WEB, managers.sourceExe || '../Manager/Bin/Win32/Release/Manager.exe');
const dbFile = path.resolve(WEB, config.database?.filename || 'data/ko_manager.sqlite');
if (fs.existsSync(dataDb)) ok(`Data.db: ${dataDb}`);
else warn(`Data.db bulunamadı: ${dataDb} (oyun verisi, harita ve Manager için gerekli)`);
if (fs.existsSync(sourceExe)) ok(`Manager.exe: ${sourceExe}`);
else warn(`Manager.exe bulunamadı: ${sourceExe} (Manager\\build.bat ile derleyin)`);
if (fs.existsSync(dbFile)) ok(`Veritabanı: ${dbFile}`);
else ok(`Veritabanı ilk açılışta oluşturulacak: ${dbFile}`);

process.exit(fatal ? 1 : needInstall ? 2 : 0);
