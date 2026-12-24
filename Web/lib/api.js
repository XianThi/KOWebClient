'use strict';
const { STAT_TEMPLATES, SKILL_TEMPLATES } = require('./build-templates');

// REST API: Manager komutları ve yönetim (oyun hesapları, sunucular, karakter eşleştirmeleri, proxyler).
// Hesapsız çalışır: giriş, panel hesabı, üyelik ve paket yoktur; tüm istekler yerel yönetici kimliğiyle yapılır.
// Veriler SQLite'ta (repository) tutulur.

const crypto = require('crypto');
const net = require('net');
const { PERMISSIONS } = require('./repository');
const { ProcessError } = require('./processes');
const fs = require('fs');
const path = require('path');
const clanmark = require('./clanmark');
const { parseProxyLine, validateProxy, parseTestUrl, testProxy, publicProxy, DEFAULT_TEST_URL } = require('./proxy');
const { normalizeWarpConfig, fetchWarpTrace } = require('./warp');
const { normalizeServerConfig, buildManagerProtocolArgs, listProtocolProfiles } = require('./server-profiles');
const { FIELD_META } = require('./conditions');
const { EVENT_TYPE_META } = require('./triggers');
const {randomUserAgent} = require('./useragent');
const {randomHwidV4} = require('./hwid');

const CHARACTER_RE = /^[^\s\\/"'<>]{1,32}$/;
const GAME_ACCOUNT_RE = /^[^\s\\/"'<>]{1,64}$/;
const HWID_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{16}$/;
const HWID_TAKEN = 'Bu HWID başka bir hesapta kullanılıyor. Lütfen HWID değerini değiştirin (↻ Yenile).';
const GAME_ACCOUNT_TAKEN = 'Bu account zaten kayıtlı';

// xxxxxxxx-xxxx-xxxx-xxxxxxxxxxxxxxxx (16 rastgele bayt = 32 hex)
function randomHwid() {
  const hex = crypto.randomBytes(16).toString('hex');
  return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16)}`;
}

class HttpError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

function readJson(req, limit = 1024 * 1024) {
  return new Promise((resolve, reject) => {
    if (req.method === 'GET' || req.method === 'HEAD' || req.method === 'DELETE') return resolve({});
    // Yalnızca JSON kabul edilir: başka sitelerden gönderilen form isteklerini (CSRF) engeller.
    if (!String(req.headers['content-type'] || '').startsWith('application/json')) {
      return reject(new HttpError(415, 'İstek JSON olmalı'));
    }
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > limit) {
        reject(new HttpError(413, 'İstek gövdesi çok büyük'));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      const text = Buffer.concat(chunks).toString('utf8');
      if (!text) return resolve({});
      try {
        const body = JSON.parse(text);
        resolve(body && typeof body === 'object' ? body : {});
      } catch {
        reject(new HttpError(400, 'Geçersiz JSON'));
      }
    });
    req.on('error', reject);
  });
}

function sendJson(res, status, body) {
  res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' });
  res.end(JSON.stringify(body));
}

function requirePort(value, label) {
  const port = Number(value);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new HttpError(400, `${label} 1-65535 arasında olmalı`);
  return port;
}

function requireHost(value, label) {
  const host = String(value || '').trim();
  if (!host || host.length > 255 || /\s/.test(host)) throw new HttpError(400, `${label} gerekli`);
  return host;
}

function createApi({ config, repo, access, hub, processes, gameData, tooltips, automation, fleet, groupTrade, templates, triggers, bosses, banWatcher, registration, progressData, clanMarksDir, bakesDir, navigationBlocks, warp }) {
  // ---------------------------------------------------------------- Yerel kimlik

  // Hesapsız çalışma: veritabanında hesap tutulmaz, giriş istenmez. Yetki katmanı (access) bu sabit yönetici
  // kimliğiyle çalışır; id null olduğu için eşleştirmelerin sahibi de null'dır.
  const LOCAL = Object.freeze({ id: null, username: 'Yerel', role: 'admin', planId: null, maxPlayers: null, expiresAt: null, disabled: false });
  const accountFromSession = () => LOCAL;
  const accountFromRequest = () => LOCAL;
  const sessionFromRequest = () => null;

  // ---------------------------------------------------------------- Görünümler

  function serverView(server) {
    const characters = repo.characters().filter((c) => c.serverId === server.id);
    const config = normalizeServerConfig(server.config);
    return { ...server, config, characters: characters.length, loaded: characters.filter((c) => c.manager).length };
  }

  function proxyAdminView(proxy) {
    return {
      id: proxy.id,
      name: proxy.name,
      type: proxy.type,
      host: proxy.host,
      port: proxy.port,
      username: proxy.username,
      hasPassword: !!proxy.password,
      maxUses: proxy.maxUses,
      enabled: proxy.enabled,
      note: proxy.note || '',
      warpConfig: proxy.type === 'warp' ? normalizeWarpConfig(proxy.warpConfig) : null,
      warpStatus: proxy.type === 'warp' && warp ? warp.statusOf(proxy.id) : null,
      uses: access.proxyUses(proxy.id),
      characters: repo.characters().filter((c) => c.proxyId === proxy.id).length,
      lastTest: proxy.lastTest || null,
      archived: !!proxy.archived,
      archivedAt: proxy.archivedAt || null,
      archivedReason: proxy.archivedReason || '',
      createdAt: proxy.createdAt,
    };
  }

  // ---------------------------------------------------------------- Doğrulama

  function cleanServerInput(body, existing) {
    const out = {};
    if (body.name !== undefined || !existing) {
      const name = String(body.name || '').trim();
      if (!name || name.length > 64) throw new HttpError(400, 'Sunucu adı gerekli (en fazla 64 karakter)');
      const other = repo.findServerByName(name);
      if (other && other.id !== existing?.id) throw new HttpError(409, 'Bu isimde bir sunucu var');
      out.name = name;
    }
    if (body.config !== undefined || !existing) {
      try {
        out.config = normalizeServerConfig(body.config !== undefined ? body.config : existing?.config, { strict: true });
      } catch (err) {
        throw new HttpError(400, err.message);
      }
    }
    const effectiveConfig = out.config || normalizeServerConfig(existing?.config);
    if (body.loginHost !== undefined || !existing) out.loginHost = requireHost(body.loginHost, 'Login IP');
    if (body.loginPort !== undefined || !existing) {
      // Boş veya 0: lobi portu bilinmiyor, Manager 15100-15115 aralığını tarar.
      const raw = body.loginPort;
      out.loginPort = raw === undefined || raw === null || raw === '' || Number(raw) === 0 ? 0 : requirePort(raw, 'Login port');
    }
    if (body.gameHost !== undefined || !existing) {
      const rawGameHost = String(body.gameHost ?? '').trim();
      if (effectiveConfig.gameHostMode === 'fixed') {
        out.gameHost = requireHost(rawGameHost, 'Game IP (sabit kipte zorunlu)');
      } else {
        out.gameHost = rawGameHost ? requireHost(rawGameHost, 'Game IP') : '';
      }
    } else if (effectiveConfig.gameHostMode === 'fixed' && !existing?.gameHost) {
      throw new HttpError(400, 'Sabit Game IP kipinde Game IP gerekli');
    }
    if (body.gamePort !== undefined || !existing) out.gamePort = requirePort(body.gamePort, 'Game port');
    if (body.enabled !== undefined) out.enabled = !!body.enabled;
    else if (!existing) out.enabled = true;
    if (body.note !== undefined) out.note = String(body.note).slice(0, 500);
    return out;
  }

  function cleanGameAccountInput(body, existing) {
    const out = {};
    if (body.account !== undefined || !existing) {
      const account = String(body.account || '').trim();
      if (!GAME_ACCOUNT_RE.test(account)) throw new HttpError(400, 'Account 1-64 karakter olmalı, boşluk içeremez');
      const other = repo.findGameAccountBy('account', account);
      if (other && other.id !== existing?.id) throw new HttpError(409, GAME_ACCOUNT_TAKEN);
      out.account = account;
    }
    if (body.password !== undefined || !existing) {
      const password = String(body.password ?? '');
      if (!password || password.length > 128) throw new HttpError(400, 'Şifre gerekli (en fazla 128 karakter)');
      out.password = password;
    }
    if (body.hwid !== undefined || !existing) {
      const hwid = String(body.hwid || '').trim().toLowerCase();
      if (!HWID_RE.test(hwid)) throw new HttpError(400, 'HWID xxxxxxxx-xxxx-xxxx-xxxxxxxxxxxxxxxx biçiminde (8-4-4-16, 0-9 a-f) olmalı');
      const other = repo.findGameAccountBy('hwid', hwid);
      if (other && other.id !== existing?.id) throw new HttpError(409, HWID_TAKEN);
      out.hwid = hwid;
    }
    if (body.useragent !== undefined || !existing) out.useragent = String(body.useragent ?? '').trim().slice(0, 300);
    if (body.label !== undefined || !existing) out.label = String(body.label ?? '').trim().slice(0, 64);
    if (body.description !== undefined || !existing) out.description = String(body.description ?? '').trim().slice(0, 500);
    // İlişkilendirme (boş: girişte liste gösterilip sorulur)
    if (body.serverName !== undefined || !existing) out.serverName = String(body.serverName ?? '').trim().slice(0, 64);
    if (body.channelName !== undefined || !existing) out.channelName = String(body.channelName ?? '').trim().slice(0, 64);
    if (body.characterName !== undefined || !existing) out.characterName = String(body.characterName ?? '').trim().slice(0, 32);
    if (body.isActive !== undefined) out.isActive = !!body.isActive;
    else if (!existing) out.isActive = true;
    return out;
  }

  function cleanCharacterInput(body, existing) {
    const out = {};
    // Sunucu, karakter adı ve oyun hesabı isteğe bağlı (hesap - proxy eşleştirmesi); en az biri (hesap ya da karakter) gerekir
    if (body.gameAccountId !== undefined) {
      if (body.gameAccountId && !repo.findGameAccount(body.gameAccountId)) throw new HttpError(400, 'Oyun hesabı bulunamadı');
      out.gameAccountId = body.gameAccountId || null;
    }
    if (body.serverId !== undefined) {
      if (body.serverId && !repo.findServer(body.serverId)) throw new HttpError(400, 'Sunucu bulunamadı');
      out.serverId = body.serverId || null;
    }
    if (body.name !== undefined) {
      const name = String(body.name || '').trim();
      if (name && !CHARACTER_RE.test(name)) throw new HttpError(400, 'Karakter adı 1-32 karakter olmalı, boşluk içeremez');
      out.name = name;
    }
    const gameAccountId = out.gameAccountId !== undefined ? out.gameAccountId : existing?.gameAccountId;
    if (!gameAccountId && !(out.name ?? existing?.name)) throw new HttpError(400, 'Oyun hesabı ya da karakter adı seçin');
    if (gameAccountId) {
      const taken = repo.characters().find((c) => c.gameAccountId === gameAccountId && c.id !== existing?.id);
      if (taken) throw new HttpError(409, `Bu oyun hesabı zaten eşleştirilmiş (${taken.name || 'adsız eşleştirme'})`);
    }
    if (body.proxyId !== undefined) {
      if (body.proxyId && !repo.findProxy(body.proxyId)) throw new HttpError(400, 'Proxy bulunamadı');
      out.proxyId = body.proxyId || null;
    }
    if (body.note !== undefined) out.note = String(body.note).slice(0, 500);

    const serverId = out.serverId !== undefined ? out.serverId : existing?.serverId;
    const name = out.name ?? existing?.name;
    const other = serverId && name ? repo.findCharacterOnServer(serverId, name) : null;
    if (other && other.id !== existing?.id) {
      throw new HttpError(409, `Bu sunucuda "${name}" karakteri zaten eşleştirilmiş`);
    }
    return out;
  }

  // Yüklü karakteri Manager'dan kaldırır (karakter kaydı silinmez).
  async function unloadCharacter(character) {
    if (!character.manager) return;
    await hub.sendCommand(character.manager, 'player.remove', { name: character.name });
    await repo.updateCharacter(character.id, { manager: null, activeProxyId: null });
  }

  // ---------------------------------------------------------------- Rotalar

  const routes = [];
  // level: 'user' | 'admin' (hesapsız çalışmada ikisi de yerel yöneticiye açıktır)
  function route(method, path, level, handler) {
    const keys = [];
    const regex = new RegExp('^' + path.replace(/:([a-zA-Z]+)/g, (_, key) => { keys.push(key); return '([^/]+)'; }) + '$');
    routes.push({ method, regex, keys, level, handler });
  }

  // ---- Yerel kimlik (üst menü)

  route('GET', '/api/me', 'user', ({ account }) => access.me(account));

  // ---- Manager'lar, karakterler, proxyler (üye)

  route('GET', '/api/managers', 'user', ({ account }) => hub.listManagers(account));

  // Sabit oyun verisi (Data.db): ulus/sınıf/ırk/bölge adları, ekipman slotları, karakter oluşturma kuralları
  route('GET', '/api/gamedata', 'user', () => gameData.view());
  // Data.db değiştirildiğinde web yeniden başlatılmadan tekrar okunur (çalışan Manager'lar yeniden başlatılınca alır)
  route('POST', '/api/admin/gamedata/reload', 'admin', () => {
    const view = gameData.load();
    tooltips.reset();
    progressData?.reset();
    return view;
  });

  // ---- Eşya kuralları (flag): oyundaki karakter başına set; karakterler arası kopyalanabilir
  const DISPOSITIONS = ['keep', 'sell', 'protect', 'warehouse', 'delete'];
  const MAX_RULES = 5000;
  function normalizeRule(itemId, body) {
    const id = Number(itemId);
    if (!Number.isSafeInteger(id) || id <= 0 || id > 0xffffffff) throw new HttpError(400, 'Geçersiz eşya');
    const pickup = body.pickup === undefined ? true : body.pickup;
    const disposition = body.disposition ?? 'keep';
    if (typeof pickup !== 'boolean') throw new HttpError(400, 'Toplama seçimi geçersiz');
    if (!DISPOSITIONS.includes(disposition)) throw new HttpError(400, 'Geçersiz son işlem');
    return { itemId: id, pickup, disposition };
  }
  const canUseSet = (account, set) => access.isAdmin(account) || !!set;
  function ruleSetView(set, account) {
    const view = { id: set.id, serverName: set.serverName, characterName: set.characterName, rules: set.rules || [], count: (set.rules || []).length };
    return view;
  }
  function visibleSet(account, id) {
    const set = repo.findItemRuleSet(id);
    if (!set || !canUseSet(account, set)) throw new HttpError(404, 'Kural seti bulunamadı');
    return set;
  }
  // Canlı karakter -> (sunucu, oyundaki ad). Sunucu adı Manager'ın "Sunucu / Kanal" bilgisinden.
  function liveIdentity(account, managerName, playerName) {
    if (!access.owns(account, managerName, playerName)) throw new HttpError(404, 'Karakter bulunamadı');
    const player = access.livePlayer(managerName, playerName);
    if (!player) throw new HttpError(404, 'Karakter bulunamadı');
    const characterName = player.info?.characterName;
    const serverName = String(player?.info?.zone || '').split(' / ')[0].trim();
    if (player.stage !== 'InGame' || !characterName || !serverName) throw new HttpError(409, 'Karakter oyunda değil');
    return { serverName, characterName, ownerId: null, player };
  }

  // Eşya kuralı değişince karakter oyundaysa Manager'a da gönderilir
  async function updateRules(id, patch) {
    const set = await repo.updateItemRuleSet(id, patch);
    automation.pushLootForSet(set).catch(() => {});
    return set;
  }

  // ---- Karakter otomasyonu (savaş asistanı, hizmetler, istekler, sohbet)

  function requireGameControl(account) {
    if (!access.isAdmin(account) && !access.can(account, 'game.control')) throw new HttpError(403, 'Yetkiniz yok (oyun içi kontrol)');
  }

  route('GET', '/api/automation', 'user', ({ account, req }) => {
    requireGameControl(account);
    const query = new URL(req.url, 'http://localhost').searchParams;
    const who = liveIdentity(account, query.get('manager') || '', query.get('player') || '');
    return { serverName: who.serverName, characterName: who.characterName, settings: automation.settingsFor(who.serverName, who.characterName) };
  });

  // Bölüm kaydedilir ve Manager'a gönderilir; Manager reddederse (geçersiz profil) hata döner, kayıt yine de saklanır
  route('PUT', '/api/automation', 'user', async ({ account, body }) => {
    requireGameControl(account);
    const managerName = String(body.manager || ''), playerName = String(body.player || '');
    const who = liveIdentity(account, managerName, playerName);
    const section = String(body.section || '');
    const current = automation.settingsFor(who.serverName, who.characterName);
    if (!(section in current)) throw new HttpError(400, `Bilinmeyen bölüm: ${section}`);
    if (!body.value || typeof body.value !== 'object' || Array.isArray(body.value)) throw new HttpError(400, 'value nesne olmalı');
    const settings = await automation.save(who, who.ownerId, { ...current, [section]: body.value });
    const result = section === 'loot'
      ? await automation.pushLoot(managerName, playerName, who)
      : await automation.pushSection(managerName, playerName, settings, section);
    if (section === 'assistant' && settings.assistant?.autoPoints?.enabled && who.player) {
      automation.syncAutoPoints(managerName, who.player, false).catch(() => {});
    }
    return { settings, applied: !!result.ok, error: result.ok ? null : result.error };
  });

  route('GET', '/api/build-templates', 'user', () => ({ stats: STAT_TEMPLATES, skills: SKILL_TEMPLATES }));

  route('POST', '/api/automation/apply-points', 'user', async ({ account, body }) => {
    requireGameControl(account);
    const managerName = String(body.manager || ''), playerName = String(body.player || '');
    const who = liveIdentity(account, managerName, playerName);
    return automation.syncAutoPoints(managerName, who.player, true);
  });

  // ---- İlerleme: görev / başarım / unvan / dönüşüm verisi (Data.db)
  route('GET', '/api/progress/quests', 'user', ({ req }) => {
    const query = new URL(req.url, 'http://localhost').searchParams;
    const ids = String(query.get('ids') || '').split(',').map(Number).filter((n) => Number.isInteger(n) && n > 0 && n < 65536).slice(0, 500);
    return progressData.quests(ids, Number(query.get('classId')) || 0, Number(query.get('nation')) || 0, query.get('profile') || '');
  });
  route('GET', '/api/progress/dialog', 'user', ({ req }) => {
    const q = new URL(req.url, 'http://localhost').searchParams;
    const ids = (k, max = 64) => String(q.get(k) || '').split(',').map(Number).filter((n) => Number.isInteger(n) && n > 0 && n < 4294967296).slice(0, max);
    return progressData.dialog({ talk: Number(q.get('talk')) || 0, menus: ids('menus'), guides: ids('guides'), items: ids('items'),
      mobs: ids('mobs'), npcs: ids('npcs'), desc: Number(q.get('desc')) || 0, profile: q.get('profile') || '' });
  });
  // Yaratık adları / arama (Data.db mob_us): ?ids=1,2 ve / veya ?q=kecoon
  route('GET', '/api/monsters', 'user', ({ req }) => {
    const q = new URL(req.url, 'http://localhost').searchParams;
    const ids = String(q.get('ids') || '').split(',').map(Number).filter((n) => Number.isInteger(n) && n > 0 && n < 4294967296).slice(0, 200);
    return progressData.monsters({ ids, q: String(q.get('q') || '').slice(0, 40) });
  });
  route('GET', '/api/progress/achievements', 'user', () => progressData.achievements());
  route('GET', '/api/progress/disguises', 'user', ({ req }) => progressData.disguises(new URL(req.url, 'http://localhost').searchParams.get('profile') || ''));

  // Klan simgesi: Manager'ın aldığı ham doku dosyası bir kez PNG'ye çevrilip clanmarks/<sunucu>/<klan>-<sürüm>.png olarak saklanır
  const markFailures = new Map(); // dosya -> zaman (çözülemeyen / alınamayan simge bir süre yeniden istenmez)
  route('GET', '/api/clanmark/:manager/:player/:clan/:version', 'user', async ({ params, account, res }) => {
    const { manager, player } = params;
    const clan = Number(params.clan), version = Number(params.version);
    if (!Number.isInteger(clan) || clan <= 0 || clan > 32767 || !Number.isInteger(version) || version <= 0 || version > 32767) throw new HttpError(400, 'Geçersiz klan');
    if (!access.owns(account, manager, player)) throw new HttpError(403, 'Bu karakter size ait değil');
    const server = String(access.livePlayer(manager, player)?.world?.server || 'genel').replace(/[^\p{L}\p{N}._-]+/gu, '_').slice(0, 64) || 'genel';
    const file = path.join(clanMarksDir, server, `${clan}-${version}.png`);
    let png = null;
    try { png = fs.readFileSync(file); } catch { /* yok */ }
    if (!png) {
      if (Date.now() - (markFailures.get(file) || 0) < 60000) throw new HttpError(404, 'Klan simgesi yok');
      const result = await hub.sendCommand(manager, 'player.action', { name: player, action: 'clan.mark', args: { clanId: clan } });
      if (!result.ok || result.data?.version !== version) {
        markFailures.set(file, Date.now());
        throw new HttpError(404, 'Klan simgesi henüz alınmadı');
      }
      try {
        png = clanmark.toPng(Buffer.from(result.data.data, 'base64'));
      } catch (err) {
        markFailures.set(file, Date.now());
        throw new HttpError(422, 'Klan simgesi çözülemedi: ' + err.message);
      }
      fs.mkdirSync(path.dirname(file), { recursive: true });
      fs.writeFileSync(file, png);
    }
    res.writeHead(200, { 'Content-Type': 'image/png', 'Cache-Control': 'private, max-age=86400' });
    res.end(png);
  });

  // Harita: bake manifestindeki sınırlar (bellekte tutulur) ve düşük çözünürlüklü harita görüntüsü (dosyadan akış)
  const mapInfo = new Map(); // "<profil>:<anahtar>" -> bilgi | null
  function safeMapProfile(v) {
    const p = String(v || '').trim();
    return /^[a-z0-9_-]{1,32}$/i.test(p) ? p : '';
  }
  function bakeInfo(key, profile = '') {
    const p = safeMapProfile(profile);
    const cacheKey = `${p}:${key}`;
    if (!mapInfo.has(cacheKey)) {
      let info = null;
      try {
        const dir = p ? path.join(bakesDir, p, String(key)) : path.join(bakesDir, String(key));
        const m = JSON.parse(fs.readFileSync(path.join(dir, 'manifest.json'), 'utf8'));
        const file = path.join(dir, path.basename(m.image.full));
        const stat = fs.statSync(file);
        info = { key, profile: p, name: m.name, bounds: m.bounds, width: m.image.width, height: m.image.height, file,
          gates: Array.isArray(m.gates) ? m.gates : null,
          etag: `"${stat.size.toString(36)}-${Math.floor(stat.mtimeMs).toString(36)}"` };
      } catch { /* bake yok */ }
      mapInfo.set(cacheKey, info);
    }
    return mapInfo.get(cacheKey);
  }
  const mapKey = (v) => {
    const key = Number(v);
    if (!Number.isInteger(key) || key <= 0 || key > 655350) throw new HttpError(400, 'Geçersiz harita');
    return key;
  };
  // Geçilmez alanlar (harita başına): rotalar bu dikdörtgenlerden geçmez
  route('GET', '/api/navigation-blocks/:key', 'user', ({ params }) => ({ areas: navigationBlocks ? navigationBlocks.get(params.key) : [] }));
  route('PUT', '/api/navigation-blocks/:key', 'user', async ({ params, body }) => {
    if (!navigationBlocks) throw new HttpError(500, 'Geçilmez alan deposu yok');
    let pushed;
    try {
      pushed = await navigationBlocks.set(params.key, body.areas);
    } catch (err) {
      throw new HttpError(400, err.message);
    }
    return { areas: navigationBlocks.get(params.key), ...pushed };
  });

  route('GET', '/api/map/:key', 'user', ({ params, req }) => {
    const profile = new URL(req.url, 'http://localhost').searchParams.get('profile') || '';
    const info = bakeInfo(mapKey(params.key), profile);
    if (!info) throw new HttpError(404, 'Bu harita için bake yok');
    const q = new URLSearchParams({ v: info.etag.slice(1, -1) });
    if (info.profile) q.set('profile', info.profile);
    return { key: info.key, profile: info.profile, name: info.name, bounds: info.bounds, width: info.width, height: info.height,
      ...(info.gates ? { gates: info.gates } : {}),
      image: `/api/map/${info.key}/image?${q.toString()}` };
  });
  route('GET', '/api/map/:key/image', 'user', ({ params, req, res }) => {
    const profile = new URL(req.url, 'http://localhost').searchParams.get('profile') || '';
    const info = bakeInfo(mapKey(params.key), profile);
    if (!info) throw new HttpError(404, 'Bu harita için bake yok');
    if (req.headers['if-none-match'] === info.etag) {
      res.writeHead(304, { ETag: info.etag });
      res.end();
      return;
    }
    res.writeHead(200, { 'Content-Type': 'image/png', 'Cache-Control': 'private, max-age=604800', ETag: info.etag });
    fs.createReadStream(info.file).on('error', () => res.destroy()).pipe(res);
  });

  // Sınıfın skill listesi (asistan ayarları için): kimliğin binlik kısmı sınıf kodudur (207xxx -> 207)
  route('GET', '/api/skills/class/:classId', 'user', ({ params, req }) => tooltips.classSkills(Number(params.classId), new URL(req.url, 'http://localhost').searchParams.get('profile') || ''));

  // Görülebilen setler (kopyalama için)
  route('GET', '/api/item-rules/sets', 'user', ({ account }) => repo.itemRuleSets()
    .filter((set) => canUseSet(account, set))
    .map((set) => ({ ...ruleSetView(set, account), rules: undefined }))
    .sort((a, b) => a.characterName.localeCompare(b.characterName, 'tr')));

  // Canlı karakterin seti (yoksa set: null)
  route('GET', '/api/item-rules/live', 'user', ({ account, req }) => {
    const query = new URL(req.url, 'http://localhost').searchParams;
    const who = liveIdentity(account, query.get('manager') || '', query.get('player') || '');
    const set = repo.findItemRuleSetFor(who.serverName, who.characterName);
    if (set && !canUseSet(account, set)) throw new HttpError(404, 'Kural seti bulunamadı');
    return { serverName: who.serverName, characterName: who.characterName, set: set ? ruleSetView(set, account) : null };
  });

  // Canlı karakter için set aç (varsa onu döner)
  route('POST', '/api/item-rules/sets', 'user', async ({ account, body }) => {
    const who = liveIdentity(account, String(body.manager || ''), String(body.player || ''));
    let set = repo.findItemRuleSetFor(who.serverName, who.characterName);
    if (set && !canUseSet(account, set)) throw new HttpError(404, 'Kural seti bulunamadı');
    if (!set) set = await repo.createItemRuleSet({ accountId: who.ownerId, serverName: who.serverName, characterName: who.characterName, rules: [] });
    return ruleSetView(set, account);
  });

  route('PUT', '/api/item-rules/sets/:id/items/:itemId', 'user', async ({ account, params, body }) => {
    const set = visibleSet(account, params.id);
    const rule = normalizeRule(params.itemId, body);
    const rules = (set.rules || []).filter((r) => r.itemId !== rule.itemId);
    if (rules.length >= MAX_RULES) throw new HttpError(400, `En fazla ${MAX_RULES} kural`);
    rules.push(rule);
    return ruleSetView(await updateRules(set.id, { rules }), account);
  });

  route('DELETE', '/api/item-rules/sets/:id/items/:itemId', 'user', async ({ account, params }) => {
    const set = visibleSet(account, params.id);
    const itemId = Number(params.itemId);
    return ruleSetView(await updateRules(set.id, { rules: (set.rules || []).filter((r) => r.itemId !== itemId) }), account);
  });

  // Karakterler arası taşıma: mode "replace" (hedef = kaynak) | "merge" (kaynaktakiler hedefin üzerine yazılır)
  route('POST', '/api/item-rules/copy', 'user', async ({ account, body }) => {
    const from = visibleSet(account, String(body.from || ''));
    const to = visibleSet(account, String(body.to || ''));
    if (from.id === to.id) throw new HttpError(400, 'Kaynak ve hedef aynı');
    const mode = body.mode === 'merge' ? 'merge' : 'replace';
    const merged = new Map((mode === 'merge' ? to.rules || [] : []).map((r) => [r.itemId, r]));
    for (const r of from.rules || []) merged.set(r.itemId, { ...r });
    if (merged.size > MAX_RULES) throw new HttpError(400, `En fazla ${MAX_RULES} kural`);
    return ruleSetView(await updateRules(to.id, { rules: [...merged.values()] }), account);
  });

  route('DELETE', '/api/item-rules/sets/:id', 'user', async ({ account, params }) => {
    const set = visibleSet(account, params.id);
    await repo.deleteItemRuleSet(set.id);
    return { ok: true };
  });

  // Item / Skill ikon + tooltip modelleri (toplu). items: [{id, count?, durabilityPercent?}], context: equipment|inventory|warehouse
  const MAX_TOOLTIPS = 200;
  route('POST', '/api/tooltip/items', 'user', ({ body }) => {
    const items = Array.isArray(body.items) ? body.items.slice(0, MAX_TOOLTIPS) : [];
    return items.map((item) => tooltips.item(item || {}, body.context, body.profile));
  });
  route('POST', '/api/tooltip/skills', 'user', ({ body }) => {
    const ids = Array.isArray(body.ids) ? body.ids.slice(0, MAX_TOOLTIPS) : [];
    return ids.map((id) => tooltips.skill(id, body.profile));
  });

  route('POST', '/api/managers/:name/command', 'user', async ({ account, params, body }) => {
    const result = await access.execute(account, params.name, body.name, body.args);
    if (!result.ok) throw new HttpError(400, result.error);
    return result;
  });

  // Eşleştirilmiş karakterler
  route('GET', '/api/characters', 'user', () => {
    // Yalnız hesap / proxy eşleştirmesi olan satırlar (karakter adı ya da sunucu yok) Manager'a yüklenemez
    const list = repo.characters().filter((c) => c.name && c.serverId);
    return list.map((c) => access.characterView(c)).sort((a, b) => a.name.localeCompare(b.name));
  });

  route('GET', '/api/proxies', 'user', ({ account }) => {
    if (!access.can(account, 'proxy.use')) return [];
    return repo.proxies().filter((p) => p.enabled && !p.archived).map((p) => publicProxy(p, access.proxyUses(p.id)));
  });

  // ---- Filo / Parti Grupları

  function fleetCall(fn) {
    return async (ctx) => {
      if (!fleet) throw new HttpError(503, 'Filo servisi etkin değil');
      try {
        return await fn(ctx);
      } catch (err) {
        if (err instanceof HttpError) throw err;
        throw new HttpError(400, err.message || 'Grup işlemi başarısız');
      }
    };
  }

  route('GET', '/api/groups', 'user', fleetCall(() => ({
    groups: fleet.listGroups(),
    players: fleet.availablePlayers(),
  })));

  route('POST', '/api/groups', 'user', fleetCall(({ body }) => fleet.createGroup(body || {})));

  route('PUT', '/api/groups/:id', 'user', fleetCall(({ params, body }) => fleet.updateGroup(params.id, body || {})));

  route('DELETE', '/api/groups/:id', 'user', fleetCall(({ params }) => fleet.deleteGroup(params.id)));

  route('POST', '/api/groups/:id/setup-party', 'user', fleetCall(({ account, params, body }) =>
    fleet.setupParty(account, params.id, body || {})));

  route('POST', '/api/groups/:id/trade', 'user', fleetCall(async ({ params, body }) => {
    if (!groupTrade) throw new HttpError(503, 'Takas servisi hazır değil');
    const group = repo.findGroup(params.id);
    if (!group) throw new HttpError(404, 'Grup bulunamadı');
    const fromKey = String(body?.fromKey || ''), toKey = String(body?.toKey || '');
    const [fMgr, fPl] = fromKey.split('\n');
    const [tMgr, tPl] = toKey.split('\n');
    if (!fMgr || !fPl || !tMgr || !tPl) throw new HttpError(400, 'Gönderen ve alıcı seçilmeli');
    const items = [];
    if (body?.slot !== undefined && body?.slot !== null && body?.slot !== '') {
      items.push({ slot: Number(body.slot), count: Number(body.count) || 0 });
    }
    return groupTrade.transfer({
      groupId: group.id,
      from: { manager: fMgr, player: fPl },
      to: { manager: tMgr, player: tPl },
      coins: Number(body?.coins) || 0,
      items,
      mode: body?.mode === 'inplace' ? 'inplace' : 'town',
      auto: false,
    });
  }));

  route('POST', '/api/groups/:id/balance-noah', 'user', fleetCall(({ params, body }) => {
    if (!groupTrade) throw new HttpError(503, 'Takas servisi hazır değil');
    return groupTrade.balanceGroupNoah(params.id, { ...(body || {}), auto: false });
  }));

  route('GET', '/api/groups/:id/trade-history', 'user', ({ params }) => ({
    history: groupTrade ? groupTrade.recentHistory(params.id) : [],
  }));

  route('POST', '/api/fleet/command', 'user', fleetCall(({ account, body }) =>
    fleet.runBatch(account, body || {})));

  // ---- Dinamik Şablonlar & Koşul Motoru

  function tplCall(fn) {
    return async (ctx) => {
      if (!templates) throw new HttpError(503, 'Şablon servisi etkin değil');
      try {
        return await fn(ctx);
      } catch (err) {
        if (err instanceof HttpError) throw err;
        throw new HttpError(400, err.message || 'Şablon işlemi başarısız');
      }
    };
  }

  route('GET', '/api/templates', 'user', tplCall(() => ({
    templates: templates.listTemplates(),
    fields: FIELD_META,
    runs: templates.listRuns({ limit: 60 }),
  })));

  route('POST', '/api/templates', 'user', tplCall(({ body }) => templates.createTemplate(body || {})));

  route('PUT', '/api/templates/:id', 'user', tplCall(({ params, body }) => templates.updateTemplate(params.id, body || {})));

  route('POST', '/api/templates/:id/duplicate', 'user', tplCall(({ params }) => templates.duplicateTemplate(params.id)));

  route('DELETE', '/api/templates/:id', 'user', tplCall(({ params }) => templates.deleteTemplate(params.id)));

  route('POST', '/api/templates/:id/dry-run', 'user', tplCall(({ params, body }) =>
    templates.dryRun(params.id, body || {})));

  route('POST', '/api/templates/:id/run', 'user', tplCall(({ account, params, body }) =>
    templates.enqueue(account, params.id, body || {})));

  route('GET', '/api/task-runs', 'user', tplCall(({ query }) => ({
    runs: templates.listRuns({ activeOnly: query.active === '1', limit: Number(query.limit) || 80 }),
  })));

  route('POST', '/api/task-runs/:id/cancel', 'user', tplCall(({ params }) =>
    templates.cancelRun(params.id)));

  // ---- Kurtarma (60 sn Restart Recovery)

  route('GET', '/api/recovery', 'user', tplCall(() => templates.recoverySnapshot()));

  route('POST', '/api/recovery/decide', 'user', tplCall(({ body }) =>
    templates.decideRecovery(body || {})));

  // ---- Arka Plan Olay Tetikleyicileri

  function trigCall(fn) {
    return async (ctx) => {
      if (!triggers) throw new HttpError(503, 'Tetikleyici servisi etkin değil');
      try {
        return await fn(ctx);
      } catch (err) {
        if (err instanceof HttpError) throw err;
        throw new HttpError(400, err.message || 'Tetikleyici işlemi başarısız');
      }
    };
  }

  route('GET', '/api/triggers', 'user', trigCall(() => ({
    triggers: triggers.listTriggers(),
    eventTypes: EVENT_TYPE_META,
  })));

  route('POST', '/api/triggers', 'user', trigCall(({ body }) => triggers.createTrigger(body || {})));

  route('PUT', '/api/triggers/:id', 'user', trigCall(({ params, body }) => triggers.updateTrigger(params.id, body || {})));

  route('DELETE', '/api/triggers/:id', 'user', trigCall(({ params }) => triggers.deleteTrigger(params.id)));

  route('POST', '/api/triggers/:id/test', 'user', trigCall(({ params }) => triggers.testFire(params.id)));

  // ---- Filo-Geneli Boss Radarı & Respawn Takipçisi

  route('GET', '/api/bosses', 'user', () => {
    if (!bosses) throw new HttpError(503, 'Boss takipçisi hazır değil');
    return bosses.snapshot();
  });

  route('POST', '/api/bosses', 'user', ({ body }) => {
    if (!bosses) throw new HttpError(503, 'Boss takipçisi hazır değil');
    try {
      const created = bosses.addManualKill(body || {});
      return { kill: created, snapshot: bosses.snapshot() };
    } catch (err) {
      throw new HttpError(400, err.message || 'Boss kaydı eklenemedi');
    }
  });

  route('DELETE', '/api/bosses/:id', 'user', ({ params }) => {
    if (!bosses) throw new HttpError(503, 'Boss takipçisi hazır değil');
    const ok = bosses.deleteKill(params.id);
    if (!ok) throw new HttpError(404, 'Boss kaydı bulunamadı');
    return { ok: true, snapshot: bosses.snapshot() };
  });

  // ---- Yarı-Otomatik Hesap Kayıt & temp.tf E-posta Doğrulama (manuel CAPTCHA)

  route('GET', '/api/register', 'admin', () => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    return registration.listSessions();
  });

  route('POST', '/api/register/start', 'admin', async ({ body }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return await registration.startSession(body || {});
    } catch (err) {
      throw new HttpError(400, err.message || 'Kayıt oturumu başlatılamadı');
    }
  });

  route('GET', '/api/register/ocr-health', 'admin', async () => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return await registration.ocrStatus();
    } catch (err) {
      throw new HttpError(400, err.message || 'OCR servisi durumu okunamadı');
    }
  });

  route('POST', '/api/register/:id/auto-solve', 'admin', ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return registration.autoSolve(params.id);
    } catch (err) {
      throw new HttpError(400, err.message || 'CAPTCHA otomatik çözülemedi');
    }
  });

  route('POST', '/api/register/:id/auto-captcha', 'admin', ({ params, body }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return registration.setAutoCaptcha(params.id, !!(body || {}).enabled);
    } catch (err) {
      throw new HttpError(400, err.message || 'Otomatik CAPTCHA ayarı değiştirilemedi');
    }
  });

  route('GET', '/api/register/:id', 'admin', ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return registration.getSession(params.id);
    } catch (err) {
      throw new HttpError(404, err.message || 'Oturum bulunamadı');
    }
  });

  route('POST', '/api/register/:id/refresh-captcha', 'admin', async ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return await registration.refreshCaptcha(params.id);
    } catch (err) {
      throw new HttpError(400, err.message || 'CAPTCHA yenilenemedi');
    }
  });

  route('POST', '/api/register/:id/submit', 'admin', async ({ params, body }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return await registration.submitRegistration(params.id, body || {});
    } catch (err) {
      throw new HttpError(400, err.message || 'Kayıt gönderilemedi');
    }
  });

  route('POST', '/api/register/:id/check-email', 'admin', async ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      await registration.checkEmailNow(params.id, true);
      return registration.getSession(params.id);
    } catch (err) {
      throw new HttpError(400, err.message || 'E-posta kontrol edilemedi');
    }
  });

  route('POST', '/api/register/:id/save-account', 'admin', async ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    try {
      return await registration.saveAccountManual(params.id);
    } catch (err) {
      throw new HttpError(400, err.message || 'Hesap kaydedilemedi');
    }
  });

  route('DELETE', '/api/register/:id', 'admin', ({ params }) => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    return registration.deleteSession(params.id);
  });

  route('DELETE', '/api/register', 'admin', () => {
    if (!registration) throw new HttpError(503, 'Kayıt servisi hazır değil');
    return registration.clearFinished();
  });

  // ---- Admin: oyun sunucuları ve protokol profilleri

  route('GET', '/api/admin/server-profiles', 'admin', () => listProtocolProfiles());

  route('GET', '/api/admin/servers', 'admin', () => repo.servers().map(serverView).sort((a, b) => a.name.localeCompare(b.name)));

  route('POST', '/api/admin/servers', 'admin', async ({ body }) => serverView(await repo.createServer({ note: '', ...cleanServerInput(body, null) })));

  route('PUT', '/api/admin/servers/:id', 'admin', async ({ params, body }) => {
    const server = repo.findServer(params.id);
    if (!server) throw new HttpError(404, 'Sunucu bulunamadı');
    await repo.updateServer(server.id, cleanServerInput(body, server));
    return serverView(server);
  });

  route('DELETE', '/api/admin/servers/:id', 'admin', async ({ params }) => {
    const server = repo.findServer(params.id);
    if (!server) throw new HttpError(404, 'Sunucu bulunamadı');
    const count = repo.characters().filter((c) => c.serverId === server.id).length;
    if (count > 0) throw new HttpError(400, `Bu sunucuya eşleştirilmiş ${count} karakter var; önce onları silin veya taşıyın`);
    await repo.deleteServer(server.id);
    return { ok: true };
  });

  function pickProbeManager(preferredName) {
    if (preferredName) {
      const m = hub.managers.get(String(preferredName));
      if (!m || !m.online) throw new HttpError(400, 'Seçilen Manager çevrimdışı');
      if (!(m.commands || []).some((c) => c?.name === 'server.probe')) {
        throw new HttpError(400, `${m.name} güncel değil (server.probe komutu yok); Manager'ı yeniden derleyip güncelleyin`);
      }
      return m;
    }
    const online = [...hub.managers.values()].filter((m) => m.online);
    if (!online.length) throw new HttpError(400, 'Test bağlantısı için çevrimiçi bir Manager gerekli (Manager süreçleri sayfasından başlatın)');
    const capable = online.find((m) => (m.commands || []).some((c) => c?.name === 'server.probe'));
    if (!capable) throw new HttpError(400, 'Çevrimiçi Manager sürümü server.probe desteklemiyor; Manager.exe derleyip Güncelle yapın');
    return capable;
  }

  async function runServerProbe(serverLike, { managerName, testGame = true, timeoutMs = 5000 } = {}) {
    const manager = pickProbeManager(managerName);
    const cfg = normalizeServerConfig(serverLike.config, { strict: true });
    const args = {
      loginHost: serverLike.loginHost,
      loginPort: Number(serverLike.loginPort || 0),
      gameHost: serverLike.gameHost || '',
      gamePort: Number(serverLike.gamePort || 15001),
      testGame: !!testGame,
      timeoutMs: Math.max(1000, Math.min(12000, Number(timeoutMs) || 5000)),
      protocol: cfg.protocol,
      clientVersion: cfg.clientVersion,
      gameHostMode: cfg.gameHostMode,
      transport: cfg.transport,
      crypto: cfg.crypto,
    };
    const res = await hub.sendCommand(manager.name, 'server.probe', args);
    if (!res.ok) throw new HttpError(400, res.error || 'Test bağlantısı başarısız');
    return { manager: manager.name, ...res.data };
  }

  route('POST', '/api/admin/servers/probe', 'admin', async ({ body }) => {
    const clean = cleanServerInput({ name: body.name || '__probe__', ...body }, null);
    return runServerProbe(clean, { managerName: body.manager, testGame: body.testGame !== false, timeoutMs: body.timeoutMs });
  });

  route('POST', '/api/admin/servers/:id/probe', 'admin', async ({ params, body }) => {
    const server = repo.findServer(params.id);
    if (!server) throw new HttpError(404, 'Sunucu bulunamadı');
    return runServerProbe(server, { managerName: body.manager, testGame: body.testGame !== false, timeoutMs: body.timeoutMs });
  });

  // ---- Admin: oyun giriş hesapları

  route('GET', '/api/admin/game-accounts', 'admin', () => repo.gameAccounts().sort((a, b) => a.account.localeCompare(b.account)));

  // Veritabanında olmayan yeni bir HWID (form açılışı ve "Yenile" butonu)
  route('GET', '/api/admin/game-accounts/new-hwid', 'admin', async () => {
    for (let i = 0; i < 10; i++) {
      const hwid = randomHwidV4();
      if (!repo.findGameAccountBy('hwid', hwid) && !(await repo.gameAccountTaken('hwid', hwid))) return { hwid };
    }
    throw new HttpError(500, 'Benzersiz HWID üretilemedi, tekrar deneyin');
  });

  route('GET', '/api/admin/game-accounts/new-useragent', 'admin', async () => {
    for (let i = 0; i < 10; i++) {
      const useragent = randomUserAgent();
      return { useragent};
    }
    throw new HttpError(500, 'User-Agent üretilemedi, tekrar deneyin');
  });
  
  // Kayıttan hemen önce veritabanında tekrar bakılır; aynı anda iki kayıt yarışırsa
  // tablodaki UNIQUE indeks ikinciyi reddeder ve o da aynı uyarıya çevrilir.
  async function saveGameAccount(data, existing) {
    if (data.hwid && (await repo.gameAccountTaken('hwid', data.hwid, existing?.id))) throw new HttpError(409, HWID_TAKEN);
    if (data.account && (await repo.gameAccountTaken('account', data.account, existing?.id))) throw new HttpError(409, GAME_ACCOUNT_TAKEN);
    try {
      return existing ? await repo.updateGameAccount(existing.id, data) : await repo.createGameAccount(data);
    } catch (err) {
      if (err?.code !== 'SQLITE_CONSTRAINT_UNIQUE') throw err;
      // SQLite iletisi çakışan kolonu yazar: "UNIQUE constraint failed: game_accounts.hwid"
      throw new HttpError(409, /hwid/i.test(err.message || err.errstr || '') ? HWID_TAKEN : GAME_ACCOUNT_TAKEN);
    }
  }

  route('POST', '/api/admin/game-accounts', 'admin', async ({ body }) => saveGameAccount(cleanGameAccountInput(body, null), null));

  route('PUT', '/api/admin/game-accounts/:id', 'admin', async ({ params, body }) => {
    const gameAccount = repo.findGameAccount(params.id);
    if (!gameAccount) throw new HttpError(404, 'Hesap bulunamadı');
    return saveGameAccount(cleanGameAccountInput(body, gameAccount), gameAccount);
  });

  route('DELETE', '/api/admin/game-accounts/:id', 'admin', async ({ params }) => {
    const gameAccount = repo.findGameAccount(params.id);
    if (!gameAccount) throw new HttpError(404, 'Hesap bulunamadı');
    await repo.deleteGameAccount(gameAccount.id);
    return { ok: true };
  });

  route('POST', '/api/admin/game-accounts/:id/archive', 'admin', async ({ params, body }) => {
    const updated = await banWatcher.archiveGameAccount(params.id, body?.reason);
    if (!updated) throw new HttpError(404, 'Hesap bulunamadı');
    return updated;
  });

  route('POST', '/api/admin/game-accounts/:id/unarchive', 'admin', async ({ params }) => {
    const updated = await banWatcher.unarchiveGameAccount(params.id);
    if (!updated) throw new HttpError(404, 'Hesap bulunamadı');
    return updated;
  });

  // ---- Admin: yardımcı sunucular (Sunucular sayfası): X3 HWID onayı ve Captcha OCR

  const SERVICE_TYPES = { x3: 'X3 Server', captcha: 'Captcha' };

  function cleanServiceServerInput(body, existing) {
    const out = {};
    if (body.type !== undefined || !existing) {
      const type = String(body.type || '');
      if (!SERVICE_TYPES[type]) throw new HttpError(400, 'Tür X3 Server veya Captcha olmalı');
      out.type = type;
    }
    if (body.host !== undefined || !existing) {
      // X3 bağlantısı isim çözmez: yalnızca IP adresi
      const host = String(body.host || '').trim();
      if (!net.isIP(host)) throw new HttpError(400, 'Geçerli bir IP adresi girin');
      out.host = host;
    }
    if (body.port !== undefined || !existing) out.port = requirePort(body.port, 'Port');
    if (body.enabled !== undefined) out.enabled = !!body.enabled;
    else if (!existing) out.enabled = true;
    if (body.note !== undefined || !existing) out.note = String(body.note ?? '').trim().slice(0, 500);

    const merged = { ...existing, ...out };
    const duplicate = repo.serviceServers().find((s) => s.id !== existing?.id && s.type === merged.type && s.host === merged.host && s.port === merged.port);
    if (duplicate) throw new HttpError(409, 'Bu sunucu zaten kayıtlı');
    return out;
  }

  // Sabit tanım: Web/service-servers.json varsa X3 ve Captcha adresleri buradan alınır (veritabanı kayıtları kullanılmaz,
  // Sunucular sayfası salt okunur gösterir). Biçim: { "x3": { "host", "port" }, "captcha": { "host", "port" } }
  const STATIC_SERVICE_FILE = path.join(__dirname, '..', 'service-servers.json');
  const staticServiceServers = (() => {
    let raw;
    try {
      raw = JSON.parse(fs.readFileSync(STATIC_SERVICE_FILE, 'utf8'));
    } catch (err) {
      if (err.code !== 'ENOENT') console.error(`[servers] ${STATIC_SERVICE_FILE} okunamadı: ${err.message}`);
      return null;
    }
    const list = [];
    for (const type of Object.keys(SERVICE_TYPES)) {
      const entry = raw?.[type];
      if (!entry) continue;
      const host = String(entry.host || '').trim();
      const port = Number(entry.port);
      if (!net.isIP(host) || !Number.isInteger(port) || port < 1 || port > 65535) {
        console.error(`[servers] service-servers.json: ${type} için geçersiz host / port`);
        continue;
      }
      list.push({ id: `static-${type}`, type, host, port, enabled: true, note: 'service-servers.json (sabit)', createdAt: 0, updatedAt: 0 });
    }
    console.log(`[servers] Sabit X3 / Captcha: ${list.map((s) => `${s.type} ${s.host}:${s.port}`).join(', ') || 'tanım yok'}`);
    return list;
  })();
  const serviceServerList = () => staticServiceServers || repo.serviceServers();
  const requireEditableServers = () => {
    if (staticServiceServers) throw new HttpError(400, 'X3 / Captcha sunucuları service-servers.json ile sabit tanımlı; dosyadan değiştirin');
  };

  // Girişte her türden aktif sunucular sırayla kullanılır (yük dağılsın diye).
  const serviceRotation = { x3: 0, captcha: 0 };
  function pickServiceServer(type) {
    const list = serviceServerList().filter((s) => s.type === type && s.enabled)
      .sort((a, b) => a.createdAt - b.createdAt);
    if (!list.length) return null;
    const server = list[serviceRotation[type] % list.length];
    serviceRotation[type] = (serviceRotation[type] + 1) % 1_000_000;
    return server;
  }
  access.pickServiceServer = pickServiceServer;

  route('GET', '/api/admin/service-servers', 'admin', () =>
    [...serviceServerList()].sort((a, b) => a.type.localeCompare(b.type) || a.createdAt - b.createdAt));

  route('POST', '/api/admin/service-servers', 'admin', async ({ body }) => {
    requireEditableServers();
    return repo.createServiceServer(cleanServiceServerInput(body, null));
  });

  route('PUT', '/api/admin/service-servers/:id', 'admin', async ({ params, body }) => {
    requireEditableServers();
    const server = repo.findServiceServer(params.id);
    if (!server) throw new HttpError(404, 'Sunucu bulunamadı');
    return repo.updateServiceServer(server.id, cleanServiceServerInput(body, server));
  });

  route('DELETE', '/api/admin/service-servers/:id', 'admin', async ({ params }) => {
    requireEditableServers();
    const server = repo.findServiceServer(params.id);
    if (!server) throw new HttpError(404, 'Sunucu bulunamadı');
    await repo.deleteServiceServer(server.id);
    return { ok: true };
  });

  // ---- Admin: test girişi (Hesaplar sayfasındaki hesapla Manager üzerinden otomatik giriş)
  // Sunucu/kanal ve karakter listesi oyun sunucusundan TCP ile alınır. Hesapla ilişkilendirilmemişse
  // Manager seçim adımında bekler, liste bu sayfada gösterilip seçim istenir.
  // Hesap şifresi yalnızca sunucu tarafında okunur ve doğrudan Manager'a gönderilir; tarayıcıya dönmez.

  const onlineManager = (name) => {
    const manager = hub.managers.get(String(name || ''));
    if (!manager || !manager.online) throw new HttpError(400, 'Manager çevrimdışı veya bulunamadı');
    return manager;
  };
  // Eski Manager sürümlerinde otomatik giriş komutu yoktur (Manager süreçleri > Güncelle).
  const supportsTestLogin = (manager) => (manager.commands || []).some((c) => c?.name === 'player.start');
  const findTestPlayer = (manager, name) => (manager.status?.players || []).find((p) => p.name === name) || null;
  // Önbellekteki durum (saniyede bir) yeni eklenen/silinen oyuncuyu kaçırabilir; Manager'a canlı sorulur.
  const livePlayer = async (manager, name) => {
    if (!manager.online) return findTestPlayer(manager, name);
    const list = await hub.sendCommand(manager.name, 'player.list', {});
    if (!list.ok || !Array.isArray(list.data)) return findTestPlayer(manager, name);
    return list.data.find((p) => p.name === name) || null;
  };
  const gameAccountView = (g) => ({
    id: g.id, account: g.account, label: g.label, hwid: g.hwid,
    serverName: g.serverName, channelName: g.channelName, characterName: g.characterName,
  });

  route('GET', '/api/admin/test-login/options', 'admin', async () => ({
    accounts: repo.gameAccounts().filter((g) => g.isActive)
      .sort((a, b) => a.account.localeCompare(b.account))
      .map((g) => {
        const pairing = repo.characters().find((c) => c.gameAccountId === g.id);
        return {
          ...gameAccountView(g),
          pairedServerId: pairing?.serverId || null,
          pairedProxyId: pairing?.proxyId || null,
          pairedCharacterName: pairing?.name || '',
        };
      }),
    servers: repo.servers().filter((s) => s.enabled)
      .sort((a, b) => a.name.localeCompare(b.name))
      .map(serverView),
    managers: [...hub.managers.values()].filter((m) => m.online).map((m) => ({
      name: m.name,
      supported: supportsTestLogin(m),
      probeSupported: (m.commands || []).some((c) => c?.name === 'server.probe'),
    })),
    services: {
      x3: serviceServerList().filter((s) => s.type === 'x3' && s.enabled).length,
      captcha: serviceServerList().filter((s) => s.type === 'captcha' && s.enabled).length,
    },
  }));

  route('POST', '/api/admin/test-login', 'admin', async ({ body }) => {
    const gameAccount = repo.findGameAccount(body.gameAccountId);
    if (!gameAccount) throw new HttpError(404, 'Hesap bulunamadı');
    if (!gameAccount.isActive) throw new HttpError(400, 'Hesap pasif');
    const manager = onlineManager(body.manager);
    if (!supportsTestLogin(manager)) {
      throw new HttpError(400, `${manager.name} eski bir Manager sürümüyle çalışıyor; Manager süreçleri sayfasında Güncelle ile yeni sürüme geçirin`);
    }

    const pairing = repo.characters().find((c) => c.gameAccountId === gameAccount.id);
    const serverId = body.serverId !== undefined ? (body.serverId || null) : (pairing?.serverId || null);
    const server = serverId ? repo.findServer(serverId) : null;
    if (serverId && !server) throw new HttpError(404, 'Seçilen sunucu bulunamadı');
    if (server && !server.enabled) throw new HttpError(400, `Sunucu pasif: ${server.name}`);

    let protocolResolved = null;
    let x3 = null;
    let captcha = null;
    if (server) {
      try {
        protocolResolved = buildManagerProtocolArgs(server, { pickServiceServer });
      } catch (err) {
        throw new HttpError(400, err.message);
      }
      x3 = protocolResolved.x3;
      captcha = protocolResolved.captcha;
    } else {
      // Geriye dönük uyumluluk: sunucu seçilmediyse eski USKO varsayılanı (Manager config + havuzdan X3/Captcha)
      x3 = pickServiceServer('x3');
      if (!x3) throw new HttpError(400, 'Sunucu seçilmedi ve aktif X3 sunucusu yok; Sunucular sayfasından oyun sunucusu veya X3 Server ekleyin');
      captcha = pickServiceServer('captcha');
    }

    // Oyuncu adı = account. Manager'da varsa ve bağlıysa önce kesilmesi istenir.
    const name = gameAccount.account;
    let existing = await livePlayer(manager, name);
    if (existing && existing.stage === 'InGame') {
      throw new HttpError(409, `${name} bu Manager'da zaten oyunda; önce bağlantıyı kesin`);
    }
    if (existing && (existing.stage !== 'Offline' || !['Idle', 'Failed'].includes(existing.loginStep))) {
      // DC sonrası kendiliğinden yeniden giriş (ör. X3 onayı beklerken) ya da yarım kalmış giriş: kesilir, yeni giriş başlar
      await hub.sendCommand(manager.name, 'player.disconnect', { name });
      for (let i = 0; i < 15; i++) {
        existing = await livePlayer(manager, name);
        if (!existing || (existing.stage === 'Offline' && ['Idle', 'Failed'].includes(existing.loginStep))) break;
        await new Promise((r) => setTimeout(r, 200));
      }
      if (existing && (existing.stage !== 'Offline' || !['Idle', 'Failed'].includes(existing.loginStep))) {
        throw new HttpError(409, `${name} için süren giriş durdurulamadı (${existing.loginStep || existing.stage}); bağlantıyı kesip yeniden deneyin`);
      }
    }
    if (!existing) {
      const added = await hub.sendCommand(manager.name, 'player.add', { name });
      if (!added.ok) throw new HttpError(400, added.error);
    }

    const args = {
      name,
      account: gameAccount.account,
      password: gameAccount.password,
      hwid: gameAccount.hwid || '',
      serverName: gameAccount.serverName || '',
      channelName: gameAccount.channelName || '',
      characterName: gameAccount.characterName || pairing?.name || '',
    };
    if (protocolResolved) {
      Object.assign(args, protocolResolved.args);
    } else {
      args.x3Enabled = true;
      args.x3Host = x3.host;
      args.x3Port = x3.port;
      args.captchaEnabled = !!captcha;
      if (captcha) {
        args.captchaHost = captcha.host;
        args.captchaPort = captcha.port;
      }
      args.otpEnabled = true;
    }

    const proxyId = body.proxyId !== undefined ? body.proxyId : pairing?.proxyId;
    if (proxyId) {
      const proxy = repo.findProxy(proxyId);
      if (proxy && proxy.enabled) {
        if (warp) {
          try {
            args.proxy = await warp.resolveEndpoint(proxy);
          } catch (err) {
            throw new HttpError(400, `WARP tüneli başlatılamadı (${proxy.name}): ${err.message}`);
          }
        } else {
          args.proxy = { type: proxy.type, host: proxy.host, port: proxy.port, username: proxy.username, password: proxy.password };
        }
      }
    }

    const started = await hub.sendCommand(manager.name, 'player.start', args);
    if (!started.ok) throw new HttpError(400, started.error);
    return {
      manager: manager.name,
      name,
      gameAccountId: gameAccount.id,
      serverId: server?.id || null,
      serverName: server?.name || null,
      protocol: protocolResolved?.config.protocol || 'usko_modern',
      player: started.data,
      x3: x3 ? `${x3.host}:${x3.port}` : null,
      captcha: captcha ? `${captcha.host}:${captcha.port}` : null,
    };
  });

  // Seçim adımında: { manager, name, gameAccountId, kind: 'server'|'character', index | slot, remember }
  route('POST', '/api/admin/test-login/select', 'admin', async ({ body }) => {
    const manager = onlineManager(body.manager);
    const name = String(body.name || '');
    const player = await livePlayer(manager, name);
    if (!player) throw new HttpError(404, 'Oyuncu bulunamadı');

    let command;
    let args;
    let patch;
    if (body.kind === 'server') {
      const choice = (player.choices?.servers || []).find((c) => c.index === Number(body.index));
      if (!choice) throw new HttpError(400, 'Sunucu listede yok veya seçim beklenmiyor');
      command = 'player.selectServer';
      args = { name, index: choice.index };
      patch = { serverName: choice.server.slice(0, 64), channelName: choice.channel.slice(0, 64) };
    } else if (body.kind === 'character') {
      const choice = (player.choices?.characters || []).find((c) => c.slot === Number(body.slot));
      if (!choice) throw new HttpError(400, 'Karakter listede yok veya seçim beklenmiyor');
      command = 'player.selectCharacter';
      args = { name, slot: choice.slot };
      patch = { characterName: choice.name.slice(0, 32) };
    } else if (body.kind === 'nation') {
      // Ulusu olmayan hesap: Data.db Nation tablosundaki uluslardan biri (hesaba kaydedilecek bir şey yok)
      if (gameData.loaded && !gameData.nationName(Number(body.nation))) throw new HttpError(400, 'Geçersiz ulus');
      command = 'player.selectNation';
      args = { name, nation: Number(body.nation) };
      patch = null;
    } else if (body.kind === 'otp') {
      // Hesap OTP istedi: 6 haneli kod Manager'a (lobi OP_OTP)
      command = 'player.otp';
      args = { name, code: String(body.code || '').trim() };
      patch = null;
    } else if (body.kind === 'back') {
      // Ulus / karakter seçiminden sunucu listesine dönüş (istemcideki Geri)
      command = 'player.back';
      args = { name };
      patch = null;
    } else if (body.kind === 'create') {
      // Boş slota karakter oluşturma; kurallar Manager'da (Data.db CharacterCreation) doğrulanır
      const c = body.character || {};
      command = 'player.createCharacter';
      args = {
        name,
        character: {
          slot: Number(c.slot), name: String(c.name || ''), race: Number(c.race), classId: Number(c.classId),
          face: Number(c.face), hair: Number(c.hair),
          attributes: Array.isArray(c.attributes) ? c.attributes.map(Number) : [],
        },
      };
      patch = null;
    } else {
      throw new HttpError(400, "kind 'server', 'character', 'nation', 'create', 'otp' veya 'back' olmalı");
    }

    const result = await hub.sendCommand(manager.name, command, args);
    if (!result.ok) throw new HttpError(400, result.error);

    let saved = false;
    if (body.remember && patch) {
      const gameAccount = repo.findGameAccount(body.gameAccountId);
      if (gameAccount && gameAccount.account === name) {
        await repo.updateGameAccount(gameAccount.id, patch);
        saved = true;
      }
    }
    return { ok: true, saved };
  });

  route('GET', '/api/admin/test-login/status', 'admin', async ({ req }) => {
    const query = new URL(req.url, 'http://localhost').searchParams;
    const manager = hub.managers.get(query.get('manager') || '');
    const name = query.get('name') || '';
    if (!manager) return { online: false, player: null, logs: [] };
    const tag = `[${name}]`;
    const player = await livePlayer(manager, name);
    return {
      online: !!manager.online,
      player,
      logs: name ? manager.logs.filter((l) => l.message.includes(tag)).slice(-150) : [],
    };
  });

  route('POST', '/api/admin/test-login/stop', 'admin', async ({ body }) => {
    const manager = onlineManager(body.manager);
    const name = String(body.name || '');
    if (!(await livePlayer(manager, name))) return { ok: true };
    await hub.sendCommand(manager.name, 'player.disconnect', { name });
    const removed = await hub.sendCommand(manager.name, 'player.remove', { name });
    if (!removed.ok) throw new HttpError(400, removed.error);
    return { ok: true };
  });

  // ---- Admin: karakter eşleştirmeleri (hesap - karakter - sunucu)

  route('GET', '/api/admin/characters', 'admin', () => repo.characters().map((c) => access.characterView(c)));

  route('POST', '/api/admin/characters', 'admin', async ({ body }) => {
    const input = cleanCharacterInput(body, null);
    const character = await repo.createCharacter({ accountId: null, gameAccountId: null, serverId: null, name: '', proxyId: null, note: '', manager: null, activeProxyId: null, ...input });
    hub.refreshAccount(character.accountId);
    return access.characterView(character);
  });

  route('PUT', '/api/admin/characters/:id', 'admin', async ({ params, body }) => {
    const character = repo.findCharacter(params.id);
    if (!character) throw new HttpError(404, 'Karakter bulunamadı');
    const input = cleanCharacterInput(body, character);
    const moving = (input.name && input.name !== character.name) || (input.serverId && input.serverId !== character.serverId);
    if (character.manager && moving) throw new HttpError(400, `Karakter ${character.manager} Manager'ında yüklü; ad/sunucu değiştirmek için önce kaldırın`);

    const previousOwner = character.accountId;
    await repo.updateCharacter(character.id, input);
    hub.refreshAccount(previousOwner);
    if (character.accountId !== previousOwner) hub.refreshAccount(character.accountId);
    return access.characterView(character);
  });

  // Oyundaki karakterden eşleştirme: { manager, player, what: 'character' | 'server' }
  // Oyuncu adı oyun hesabıdır (Test girişi); hesabın kayıtlı sunucu / kanal / karakteri ve hesabın eşleştirme satırı güncellenir.
  route('POST', '/api/admin/pairing/bind', 'admin', async ({ body }) => {
    const manager = onlineManager(body.manager);
    const name = String(body.player || '');
    const player = await livePlayer(manager, name);
    if (!player || player.stage !== 'InGame') throw new HttpError(400, 'Karakter oyunda değil');
    const gameAccount = repo.findGameAccountBy('account', name);
    if (!gameAccount) throw new HttpError(404, `"${name}" Hesaplar sayfasında kayıtlı bir oyun hesabı değil`);
    const what = body.what === 'server' ? 'server' : 'character';
    const characterName = String(player.info?.characterName || '').slice(0, 32);
    const serverName = String(player.world?.server || '').slice(0, 64);
    const channelName = String(player.world?.channel || '').slice(0, 64);
    if (what === 'character' && !characterName) throw new HttpError(400, 'Karakter adı henüz bilinmiyor');
    if (what === 'server' && !serverName) throw new HttpError(400, 'Bağlanılan sunucu bilinmiyor (Manager güncel değil)');

    // 1) Oyun hesabı: sonraki girişte aynı sunucu / kanal / karakter otomatik seçilir
    const accountPatch = what === 'character' ? { characterName } : { serverName, channelName };
    await repo.updateGameAccount(gameAccount.id, accountPatch);

    // 2) Eşleştirme satırı (yoksa bu admin üyeliğine açılır); sunucu, Sunucular sayfasındaki aynı adlı kayıt ise bağlanır
    const server = serverName ? repo.findServerByName(serverName) : null;
    let pairing = repo.characters().find((c) => c.gameAccountId === gameAccount.id);
    const patch = what === 'character' ? { name: characterName } : { serverId: server?.id || pairing?.serverId || null };
    if (what === 'character' && server && !pairing?.serverId) patch.serverId = server.id;
    const serverId = patch.serverId !== undefined ? patch.serverId : pairing?.serverId;
    const other = serverId && (patch.name ?? pairing?.name) ? repo.findCharacterOnServer(serverId, patch.name ?? pairing?.name) : null;
    if (other && other.id !== pairing?.id) throw new HttpError(409, `Bu sunucuda "${other.name}" zaten başka bir eşleştirmede`);
    if (pairing) await repo.updateCharacter(pairing.id, patch);
    else {
      pairing = await repo.createCharacter({
        accountId: null, gameAccountId: gameAccount.id, serverId: null, name: '', proxyId: null, note: '', manager: null, activeProxyId: null, ...patch,
      });
    }
    hub.refreshAccount(pairing.accountId);
    return {
      ok: true, what, gameAccount: gameAccount.account, characterName: what === 'character' ? characterName : undefined,
      serverName: what === 'server' ? serverName : undefined, channelName: what === 'server' ? channelName : undefined,
      serverLinked: !!server,
    };
  });

  route('POST', '/api/admin/characters/:id/unload', 'admin', async ({ params }) => {
    const character = repo.findCharacter(params.id);
    if (!character) throw new HttpError(404, 'Karakter bulunamadı');
    await unloadCharacter(character);
    return access.characterView(character);
  });

  route('POST', '/api/admin/characters/:id/archive', 'admin', async ({ params, body }) => {
    const updated = await banWatcher.archiveCharacter(params.id, body?.reason);
    if (!updated) throw new HttpError(404, 'Karakter bulunamadı');
    return access.characterView(updated);
  });

  route('POST', '/api/admin/characters/:id/unarchive', 'admin', async ({ params }) => {
    const updated = await banWatcher.unarchiveCharacter(params.id);
    if (!updated) throw new HttpError(404, 'Karakter bulunamadı');
    return access.characterView(updated);
  });

  route('DELETE', '/api/admin/characters/:id', 'admin', async ({ params }) => {
    const character = repo.findCharacter(params.id);
    if (!character) throw new HttpError(404, 'Karakter bulunamadı');
    await unloadCharacter(character);
    await repo.deleteCharacter(character.id);
    hub.refreshAccount(character.accountId);
    return { ok: true };
  });

  // ---- Admin: proxyler & Cloudflare WARP

  function defaultWarpName(cfg) {
    if (cfg.mode === 'http3') return 'Cloudflare WARP (HTTP/3)';
    if (cfg.mode === 'l4') return 'Cloudflare WARP (L4)';
    return 'Cloudflare WARP';
  }

  route('GET', '/api/admin/warp/status', 'admin', () => (warp ? warp.overview() : { installed: false, runningCount: 0 }));

  route('POST', '/api/admin/warp/install', 'admin', async () => {
    if (!warp) throw new HttpError(500, 'WARP yöneticisi hazır değil');
    try {
      await warp.installBinary();
      return warp.overview();
    } catch (err) {
      throw new HttpError(500, err.message);
    }
  });

  route('GET', '/api/admin/proxies', 'admin', () => repo.proxies().map(proxyAdminView));

  route('GET', '/api/admin/proxies/test-url', 'admin', () => ({ url: config.proxyTestUrl || DEFAULT_TEST_URL }));

  route('POST', '/api/admin/proxies', 'admin', async ({ body }) => {
    let input;
    try {
      input = validateProxy(body);
    } catch (err) {
      throw new HttpError(400, err.message);
    }
    if (input.type === 'warp' && !input.port && warp) {
      input.port = await warp.allocatePort();
    }
    const defaultName = input.type === 'warp' ? defaultWarpName(input.warpConfig) : `${input.host}:${input.port}`;
    const proxy = await repo.createProxy({
      ...input,
      name: String(body.name || '').trim().slice(0, 64) || defaultName,
      enabled: body.enabled !== undefined ? !!body.enabled : true,
      note: String(body.note || '').slice(0, 500),
    });
    if (proxy.type === 'warp' && proxy.enabled && warp && warp.isInstalled()) {
      await warp.start(proxy).catch(() => {});
    }
    return proxyAdminView(proxy);
  });

  route('POST', '/api/admin/proxies/import', 'admin', async ({ body }) => {
    const lines = String(body.text || '').split(/\r?\n/);
    const errors = [];
    const toCreate = [];
    const exists = (input) => [...repo.proxies(), ...toCreate].some((p) => p.host === input.host && p.port === input.port && p.username === input.username);
    for (const line of lines) {
      try {
        const parsed = parseProxyLine(line, body.type || 'socks5');
        if (!parsed) continue;
        const input = validateProxy({ ...parsed, maxUses: body.maxUses });
        if (exists(input)) {
          errors.push(`Zaten var: ${input.host}:${input.port}`);
          continue;
        }
        toCreate.push({ ...input, name: `${input.host}:${input.port}`, enabled: true, note: '' });
      } catch (err) {
        errors.push(err.message);
      }
    }
    await repo.createProxies(toCreate);
    return { added: toCreate.length, errors };
  });

  route('PUT', '/api/admin/proxies/:id', 'admin', async ({ params, body }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    const prevType = proxy.type;
    const prevEnabled = proxy.enabled;
    const prevPort = proxy.port;
    const prevWarpJson = JSON.stringify(proxy.warpConfig || {});
    let input;
    try {
      // Şifre alanı boş bırakılırsa mevcut şifre korunur.
      input = validateProxy({
        ...proxy,
        ...body,
        password: body.password ? body.password : proxy.password,
        warpConfig: body.warpConfig !== undefined ? body.warpConfig : proxy.warpConfig,
      });
    } catch (err) {
      throw new HttpError(400, err.message);
    }
    if (input.type === 'warp' && !input.port && warp) {
      input.port = await warp.allocatePort(new Set([proxy.id]));
    }
    if (body.clearPassword) input.password = '';
    if (body.name !== undefined) {
      const fallback = input.type === 'warp' ? defaultWarpName(input.warpConfig) : `${input.host}:${input.port}`;
      input.name = String(body.name).trim().slice(0, 64) || fallback;
    }
    if (body.enabled !== undefined) input.enabled = !!body.enabled;
    if (body.note !== undefined) input.note = String(body.note).slice(0, 500);
    await repo.updateProxy(proxy.id, input);

    if (warp) {
      const nextWarpJson = JSON.stringify(proxy.warpConfig || {});
      if (prevType === 'warp' && proxy.type !== 'warp') {
        await warp.remove(proxy.id);
      } else if (proxy.type === 'warp') {
        if (!proxy.enabled) {
          await warp.stop(proxy.id);
        } else if (
          prevType !== 'warp'
          || !prevEnabled
          || prevPort !== proxy.port
          || prevWarpJson !== nextWarpJson
        ) {
          if (warp.isInstalled()) await warp.start(proxy).catch(() => {});
        }
      }
    }
    return proxyAdminView(proxy);
  });

  route('DELETE', '/api/admin/proxies/:id', 'admin', async ({ params }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    if (proxy.type === 'warp' && warp) await warp.remove(proxy.id);
    await repo.deleteProxy(params.id);
    return { ok: true };
  });

  route('POST', '/api/admin/proxies/:id/warp/start', 'admin', async ({ params }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    if (proxy.type !== 'warp') throw new HttpError(400, 'Bu kayıt WARP proxy değil');
    try {
      await warp.start(proxy);
    } catch (err) {
      throw new HttpError(400, err.message);
    }
    return proxyAdminView(proxy);
  });

  route('POST', '/api/admin/proxies/:id/warp/stop', 'admin', async ({ params }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    if (proxy.type !== 'warp') throw new HttpError(400, 'Bu kayıt WARP proxy değil');
    await warp.stop(proxy.id);
    return proxyAdminView(proxy);
  });

  route('POST', '/api/admin/proxies/:id/warp/rotate', 'admin', async ({ params, body }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    if (proxy.type !== 'warp') throw new HttpError(400, 'Bu kayıt WARP proxy değil');
    try {
      await warp.rotate(proxy, { resetIdentity: !!body.resetIdentity });
    } catch (err) {
      throw new HttpError(400, err.message);
    }
    return proxyAdminView(proxy);
  });

  function testTarget(body) {
    try {
      return parseTestUrl(body.url || config.proxyTestUrl || DEFAULT_TEST_URL);
    } catch (err) {
      throw new HttpError(400, err.message);
    }
  }

  async function runProxyTest(proxy, target) {
    if (proxy.type === 'warp' && warp) {
      const started = Date.now();
      let resolved;
      try {
        resolved = await warp.resolveEndpoint(proxy);
      } catch (err) {
        return { ok: false, error: err.message, status: null, ms: Date.now() - started, at: Date.now(), target: target.url };
      }
      const result = await testProxy(resolved, target);
      if (result.ok) {
        const cfg = normalizeWarpConfig(proxy.warpConfig);
        const trace = await fetchWarpTrace(resolved.port, '127.0.0.1', 8000, cfg.ipMode).catch(() => null);
        const t = warp.tunnels.get(proxy.id);
        if (trace && t) {
          t.exitIp = trace.ip;
          t.exitLoc = trace.loc;
          t.exitColo = trace.colo;
          t.warpState = trace.warp;
        }
      }
      return result;
    }
    return testProxy(proxy, target);
  }

  route('POST', '/api/admin/proxies/:id/test', 'admin', async ({ params, body }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    const result = await runProxyTest(proxy, testTarget(body));
    const patch = { lastTest: result };
    if (result.ok && proxy.archived) {
      patch.archived = false;
      patch.archivedAt = null;
      patch.archivedReason = '';
      patch.enabled = true;
    }
    const updated = await repo.updateProxy(proxy.id, patch);
    return proxyAdminView(updated);
  });

  route('POST', '/api/admin/proxies/test-all', 'admin', async ({ body }) => {
    const target = testTarget(body);
    const includeArchived = body?.includeArchived === true;
    const autoArchiveFailed = body?.autoArchiveFailed !== false;
    const queue = repo.proxies().filter((p) => includeArchived || !p.archived);
    const worker = async () => {
      for (let proxy = queue.shift(); proxy; proxy = queue.shift()) {
        const result = await runProxyTest(proxy, target);
        const patch = { lastTest: result };
        if (result.ok) {
          patch.archived = false;
          patch.archivedAt = null;
          patch.archivedReason = '';
          patch.enabled = true;
        } else if (autoArchiveFailed) {
          patch.archived = true;
          patch.archivedAt = Date.now();
          patch.archivedReason = String(result.error || 'Toplu test başarısız').slice(0, 200);
          patch.enabled = false;
        }
        await repo.updateProxy(proxy.id, patch);
      }
    };
    await Promise.all(Array.from({ length: 10 }, worker));
    return repo.proxies().map(proxyAdminView);
  });

  route('POST', '/api/admin/proxies/:id/archive', 'admin', async ({ params, body }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    if (proxy.type === 'warp' && warp) await warp.stop(proxy.id).catch(() => {});
    const updated = await repo.updateProxy(proxy.id, {
      enabled: false,
      archived: true,
      archivedAt: Date.now(),
      archivedReason: String(body?.reason || 'Manuel arşivlendi').slice(0, 200),
    });
    return proxyAdminView(updated);
  });

  route('POST', '/api/admin/proxies/:id/unarchive', 'admin', async ({ params }) => {
    const proxy = repo.findProxy(params.id);
    if (!proxy) throw new HttpError(404, 'Proxy bulunamadı');
    const updated = await repo.updateProxy(proxy.id, {
      enabled: true,
      archived: false,
      archivedAt: null,
      archivedReason: '',
    });
    return proxyAdminView(updated);
  });

  // ---- Admin: Manager süreçleri

  route('GET', '/api/admin/processes', 'admin', () => processes.overview());

  route('POST', '/api/admin/processes', 'admin', async ({ body }) => {
    const proc = await processes.register({ label: body.label, maxCharacters: body.maxCharacters ?? 8 });
    if (body.start) await processes.start(proc.id);
    return { id: proc.id };
  });

  route('PUT', '/api/admin/processes/:id', 'admin', async ({ params, body }) => {
    await processes.update(params.id, { label: body.label, maxCharacters: body.maxCharacters });
    return { ok: true };
  });

  for (const action of ['start', 'stop', 'restart', 'upgrade']) {
    route('POST', `/api/admin/processes/:id/${action}`, 'admin', async ({ params }) => {
      await processes[action](params.id);
      return { ok: true };
    });
  }

  route('DELETE', '/api/admin/processes/:id', 'admin', async ({ params }) => {
    await processes.remove(params.id);
    return { ok: true };
  });

  // EXE sürüm etiketi (etiketli sürüm "onaylı" kabul edilir)
  route('PUT', '/api/admin/builds/:id', 'admin', async ({ params, body }) => {
    const id = params.id === 'current' ? (await processes.currentBuild()).id : params.id;
    await processes.setBuildLabel(id, body.label);
    return { ok: true };
  });

  // ---------------------------------------------------------------- Dağıtıcı

  async function handle(req, res, pathname, ip) {
    const match = routes.find((r) => r.method === req.method && r.regex.test(pathname));
    if (!match) {
      const exists = routes.some((r) => r.regex.test(pathname));
      sendJson(res, exists ? 405 : 404, { ok: false, error: exists ? 'Yöntem desteklenmiyor' : 'Bilinmeyen API' });
      return;
    }

    try {
      const params = {};
      const values = match.regex.exec(pathname).slice(1);
      match.keys.forEach((key, i) => { params[key] = decodeURIComponent(values[i]); });

      const session = null;
      const account = LOCAL;

      const body = await readJson(req);
      const result = await match.handler({ req, res, params, body, session, account, ip });
      if (!res.headersSent) sendJson(res, 200, result === undefined ? { ok: true } : result);
    } catch (err) {
      if (err instanceof HttpError) {
        sendJson(res, err.status, { ok: false, error: err.message });
      } else if (err instanceof ProcessError) {
        sendJson(res, 400, { ok: false, error: err.message });
      } else if (err?.code === 'SQLITE_CONSTRAINT_UNIQUE') {
        sendJson(res, 409, { ok: false, error: 'Bu kayıt zaten var' });
      } else if (err?.code === 'SQLITE_CONSTRAINT_FOREIGNKEY') {
        sendJson(res, 400, { ok: false, error: 'Kayıt başka kayıtlarda kullanılıyor' });
      } else {
        console.error('[api]', err);
        sendJson(res, 500, { ok: false, error: 'Sunucu hatası' });
      }
    }
  }

  return { handle, accountFromRequest, sessionFromRequest, accountFromSession };
}

module.exports = { createApi, HttpError };
