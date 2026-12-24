'use strict';

// KO Manager Web Paneli
//  - HTTP üzerinden panel sayfaları (public/) ve REST API (/api/...) sunar.
//  - Veriler tek bir SQLite dosyasında (Node.js yerleşik node:sqlite) tutulur; dosya ve tablolar yoksa açılışta oluşturulur.
//  - Hesapsız çalışır: giriş, panel hesabı ve kurulum yoktur; panel açıldığında doğrudan kullanılır.
//  - /ws/manager : C++ Manager'ların bağlandığı WebSocket ucu (managerKey ile korunur).
//  - /ws/ui      : Tarayıcı panelinin bağlandığı WebSocket ucu.
// HTTPS gerektirmez; Windows sunucuda `node server.js` (veya start.bat) ile doğrudan çalışır.

const http = require('http');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { WebSocketServer } = require('ws');

const Hub = require('./lib/hub');
const { Automation } = require('./lib/automation');
const { Repository } = require('./lib/repository');
const { Access } = require('./lib/access');
const { createApi } = require('./lib/api');
const { ProcessSupervisor } = require('./lib/processes');
const { GameData } = require('./lib/gamedata');
const { Tooltips } = require('./lib/tooltips');
const { NavigationBlocks } = require('./lib/navigation-blocks');
const { ProgressData } = require('./lib/progress-data');
const { FleetService } = require('./lib/fleet');
const { GroupTradeService } = require('./lib/group-trade');
const { TemplateRunner } = require('./lib/template-runner');
const { TriggerWatcher } = require('./lib/triggers');
const { BossTracker } = require('./lib/bosses');
const { BanWatcher } = require('./lib/ban-watcher');
const { RegistrationService } = require('./lib/registration');
const { WarpManager } = require('./lib/warp');
const { ensureDefaultConfig, ensureRuntimeEnvironment } = require('./lib/bootstrap');

const ROOT = __dirname;
const PUBLIC_DIR = path.join(ROOT, 'public');
const CONFIG_PATH = path.join(ROOT, 'config.json');

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

// ------------------------------------------------------------------ Ayarlar

function loadConfig() {
  if (ensureDefaultConfig(CONFIG_PATH)) {
    console.log(`[init] Varsayılan config.json oluşturuldu: ${CONFIG_PATH}`);
  }
  const defaults = {
    host: '0.0.0.0',
    port: 8080,
    managerKey: 'change-me',
    database: {
      // SQLite veritabanı dosyası (Web klasörüne göre); yoksa açılışta oluşturulur
      filename: 'data/ko_manager.sqlite',
    },
    proxyTestUrl: 'https://www.google.com.tr',
    managers: {
      // Manager\build.bat çıktısı (Release x86)
      sourceExe: '../Manager/Bin/Win32/Release/Manager.exe',
      dataDir: 'managers',
      // Manager'ların açılışta salt okunur yüklediği sabit oyun verisi (SQLite)
      dataDb: '../Data.db',
      // Harita bake'leri (<klasör>/<anahtar>/navigation.bin, manifest.json, <anahtar>.png); Web ve Manager'lar ortak kullanır.
      // Boşsa Data.db'nin yanındaki Bakes klasörü.
      bakesDir: 'public/levelbakes',
    },
    commandTimeoutMs: 15000,
    logHistory: 500,
  };

  let fileConfig = {};
  try {
    fileConfig = JSON.parse(fs.readFileSync(CONFIG_PATH, 'utf8'));
  } catch (err) {
    if (err.code !== 'ENOENT') console.error(`[config] ${CONFIG_PATH} okunamadı: ${err.message}`);
  }

  const config = {
    ...defaults,
    ...fileConfig,
    managers: { ...defaults.managers, ...(fileConfig.managers || {}) },
    database: { ...defaults.database, ...(fileConfig.database || {}) },
  };
  if (process.env.PORT) config.port = Number(process.env.PORT);
  if (process.env.HOST) config.host = process.env.HOST;
  if (process.env.MANAGER_KEY) config.managerKey = process.env.MANAGER_KEY;
  // Veritabanı dosyası ortam değişkeniyle de verilebilir
  if (process.env.DB_FILENAME) config.database.filename = process.env.DB_FILENAME;
  if (process.env.MANAGERS_DATA_DIR) config.managers.dataDir = process.env.MANAGERS_DATA_DIR;
  // Eski anahtar (managers.dataPak) yedek olarak okunur
  if (fileConfig.managers?.dataPak && !fileConfig.managers?.dataDb) config.managers.dataDb = fileConfig.managers.dataPak;
  return config;
}

const config = loadConfig();
let repo;

// ------------------------------------------------------------------ Bileşenler

const hub = new Hub({ commandTimeoutMs: config.commandTimeoutMs, logHistory: config.logHistory });
let access;
let api;
let processes;
let templates;
let groupTrade;
let triggers;
let registration;
let warp;

// ------------------------------------------------------------------ HTTP

function clientIp(req) {
  return (req.socket.remoteAddress || '').replace(/^::ffff:/, '');
}

function serveStatic(req, res, pathname) {
  let relative;
  try {
    relative = decodeURIComponent(pathname);
  } catch {
    res.writeHead(400);
    res.end();
    return;
  }
  if (relative === '/' || relative === '') relative = '/index.html';

  const filePath = path.normalize(path.join(PUBLIC_DIR, relative));
  // Harita bake'leri (public/levelbakes) statik sunulmaz: görüntü /api/map/:key/image ile verilir, navigation.bin dışarı açılmaz
  if (filePath.toLowerCase().startsWith(path.join(PUBLIC_DIR, 'levelbakes').toLowerCase() + path.sep)) {
    res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('Bulunamadı');
    return;
  }
  if (!filePath.startsWith(PUBLIC_DIR + path.sep)) {
    res.writeHead(403);
    res.end('Forbidden');
    return;
  }

  fs.stat(filePath, (err, stat) => {
    if (err || !stat.isFile()) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('Bulunamadı');
      return;
    }
    res.writeHead(200, {
      'Content-Type': MIME[path.extname(filePath).toLowerCase()] || 'application/octet-stream',
      'Content-Length': stat.size,
      'Cache-Control': relative.startsWith('/icons/') ? 'public, max-age=86400' : 'no-cache',
    });
    if (req.method === 'HEAD') {
      res.end();
      return;
    }
    fs.createReadStream(filePath).pipe(res);
  });
}

const server = http.createServer(async (req, res) => {
  // Temel güvenlik başlıkları
  res.setHeader('X-Content-Type-Options', 'nosniff');
  res.setHeader('X-Frame-Options', 'DENY');
  res.setHeader('Referrer-Policy', 'same-origin');

  let url;
  try {
    url = new URL(req.url, 'http://localhost');
  } catch {
    res.writeHead(400);
    res.end();
    return;
  }

  try {
    if (url.pathname.startsWith('/api/')) {
      await api.handle(req, res, url.pathname, clientIp(req));
    } else if (req.method === 'GET' || req.method === 'HEAD') {
      serveStatic(req, res, url.pathname);
    } else {
      res.writeHead(405);
      res.end();
    }
  } catch (err) {
    console.error('[http]', err);
    if (!res.headersSent) {
      res.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('Sunucu hatası');
    } else {
      res.end();
    }
  }
});

// ------------------------------------------------------------------ WebSocket

const wss = new WebSocketServer({ noServer: true, maxPayload: 16 * 1024 * 1024 });

function safeEqual(a, b) {
  const ba = Buffer.from(String(a));
  const bb = Buffer.from(String(b));
  return ba.length === bb.length && crypto.timingSafeEqual(ba, bb);
}

function rejectUpgrade(socket, status, text) {
  socket.write(`HTTP/1.1 ${status} ${text}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
  socket.destroy();
}

server.on('upgrade', (req, socket, head) => {
  let url;
  try {
    url = new URL(req.url, 'http://localhost');
  } catch {
    rejectUpgrade(socket, 400, 'Bad Request');
    return;
  }
  const address = clientIp(req);

  if (url.pathname === '/ws/manager') {
    if (!safeEqual(url.searchParams.get('key') || '', config.managerKey)) {
      console.warn(`[ws] Geçersiz managerKey ile bağlantı reddedildi (${address})`);
      rejectUpgrade(socket, 401, 'Unauthorized');
      return;
    }
    wss.handleUpgrade(req, socket, head, (ws) => hub.addManager(ws, { name: url.searchParams.get('name'), address }));
    return;
  }

  if (url.pathname === '/ws/ui') {
    // Hesapsız: panel bağlantısı yerel yönetici kimliğiyle açılır
    wss.handleUpgrade(req, socket, head, (ws) => hub.addUi(ws, () => api.accountFromSession(null)));
    return;
  }

  rejectUpgrade(socket, 404, 'Not Found');
});

// ------------------------------------------------------------------ Başlat

async function main() {
  const boot = ensureRuntimeEnvironment({ rootDir: ROOT, configPath: CONFIG_PATH, config });
  if (boot.created.length) {
    console.log(`[init] Eksik ortam dosyaları/klasörleri oluşturuldu (${boot.created.length}): ${boot.created.join(', ')}`);
  }
  const dbFile = path.resolve(ROOT, config.database.filename || 'data/ko_manager.sqlite');
  try {
    repo = Repository.open(dbFile);
    console.log(`[db] SQLite: ${dbFile}`);
  } catch (err) {
    console.error(`[db] SQLite veritabanı açılamadı (${dbFile}): ${err.message}`);
    console.error('[db] config.json > database.filename yolunu kontrol edin.');
    process.exit(1);
  }
  warp = new WarpManager({ rootDir: ROOT, config, repo });
  access = new Access({ repo, hub, warp });
  hub.access = access;
  // Manager'larla ortak sabit oyun verisi (Data.db); aynı yol Manager'lara da verilir
  const gameData = new GameData(path.resolve(ROOT, config.managers.dataDb));
  gameData.load();
  // Item/Skill ikon ve tooltipleri (Data.db + public/icons); veri ilk istekte yüklenir
  const tooltips = new Tooltips({ gameData, iconsDir: path.join(PUBLIC_DIR, 'icons') });
  // Görev / başarım / dönüşüm verisi (Data.db, ilk istekte yüklenir); klan simgeleri PNG olarak clanmarks/ altına kaydedilir
  const progressData = new ProgressData({ gameData });
  const clanMarksDir = path.join(ROOT, 'clanmarks');
  // Harita bake'leri: Manager'larla aynı klasör (config managers.bakesDir; boşsa Data.db'nin yanındaki Bakes/<anahtar>/)
  const bakesDir = config.managers.bakesDir
    ? path.resolve(ROOT, config.managers.bakesDir)
    : path.join(path.dirname(gameData.file), 'Bakes');
  // Geçilmez alanlar: Data.db'nin yanındaki NavigationBlocks/; Manager bağlanınca gönderilir
  const navigationBlocks = new NavigationBlocks({ dir: path.join(path.dirname(gameData.file), 'NavigationBlocks'), hub });
  hub.connectHooks.push((name) => navigationBlocks.push(name));
  hub.connectHooks.push((name) => access.restoreManagerPlayers(name));
  processes = new ProcessSupervisor({ rootDir: ROOT, config, repo, hub, gameData, bakesDir });
  hub.isManagerPiped = (name) => processes.isPiped(name);
  const automation = new Automation({ repo, hub, tooltips });
  const fleet = new FleetService({ repo, hub, access, automation });
  groupTrade = new GroupTradeService({ repo, hub, automation });
  groupTrade.start();
  templates = new TemplateRunner({ repo, hub, access, automation, fleet, tooltips });
  triggers = new TriggerWatcher({ repo, hub, templates, fleet });
  const bosses = new BossTracker({ repo, hub });
  const banWatcher = new BanWatcher({ repo, hub });
  registration = new RegistrationService({ repo, hub, access, warp });
  api = createApi({ config, repo, access, hub, processes, gameData, tooltips, automation, fleet, groupTrade, templates, triggers, bosses, banWatcher, registration, progressData, clanMarksDir, bakesDir, navigationBlocks, warp });

  await processes.init();
  warp.syncEnabled().catch((err) => console.warn('[warp] Başlangıç senkronizasyonu hatası:', err.message));

  server.on('error', (err) => {
    if (err.code === 'EADDRINUSE') console.error(`[http] ${config.port} portu kullanımda. config.json içindeki "port" değerini değiştirin.`);
    else console.error('[http]', err);
    process.exit(1);
  });

  server.listen(config.port, config.host, () => {
    console.log(`KO Manager Web paneli çalışıyor: http://${config.host === '0.0.0.0' ? 'localhost' : config.host}:${config.port}`);
    console.log(`Manager bağlantı adresi: ws://<sunucu-ip>:${config.port}/ws/manager`);
    if (config.managerKey === 'change-me') console.warn('UYARI: config.json içindeki managerKey varsayılan değerde, değiştirmeniz önerilir.');
  });
}

function shutdown() {
  console.log('Kapatılıyor...');
  hub.close();
  triggers?.close();
  groupTrade?.stop();
  registration?.close();
  templates?.close();
  warp?.close();
  processes?.close();
  try { repo?.close(); } catch { /* zaten kapalı */ }
  for (const ws of wss.clients) ws.terminate();
  server.close(() => process.exit(0));
  setTimeout(() => process.exit(0), 2000).unref();
}
process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
