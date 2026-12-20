'use strict';

// SQLite (node:sqlite, tek dosya) üzerinde veri erişim katmanı.
// Web sunucusu veritabanının tek yazarı olduğu için tüm kayıtlar başlangıçta belleğe alınır;
// okumalar bellekten (senkron), yazmalar önce SQLite'a sonra belleğe yapılır (write-through).

const crypto = require('crypto');

const PERMISSIONS = {
  'players.manage': 'Karakterleri Manager\'a yükleme/kaldırma, Login ve Game bağlantısı',
  'proxy.use': 'Proxy seçerek bağlanma',
  'packet.send': 'Ham (hex) paket gönderme',
  'logs.view': 'Kendi karakterlerinin loglarını görme',
  'game.control': 'Oyun içi kontrol ve otomasyon (yürüme, savaş asistanı, hizmetler)',
};

// ------------------------------------------------------------------ Dönüşümler

const toDate = (ms) => (ms === null || ms === undefined ? null : new Date(ms));
function fromDate(value) {
  if (value === null || value === undefined) return null;
  if (value instanceof Date) return value.getTime();
  if (typeof value === 'number') return value;
  const parsed = Date.parse(value);
  return Number.isNaN(parsed) ? null : parsed;
}
const toBool = (v) => v === true || v === 1 || v === '1';
const toIntOrNull = (v) => (v === null || v === undefined ? null : Number(v));

// Alan tanımı: camelCase anahtar -> [kolon, tip]
const SCHEMAS = {
  servers: {
    id: ['id'], name: ['name'], loginHost: ['login_host'], loginPort: ['login_port', 'int'], gameHost: ['game_host'],
    gamePort: ['game_port', 'int'], enabled: ['enabled', 'bool'], note: ['note'], config: ['config', 'jsonobj'],
    createdAt: ['created_at', 'date'],
  },
  proxies: {
    id: ['id'], name: ['name'], type: ['type'], host: ['host'], port: ['port', 'int'], username: ['username'], password: ['password'],
    maxUses: ['max_uses', 'int'], enabled: ['enabled', 'bool'], note: ['note'], warpConfig: ['warp_config', 'jsonobj'],
    archived: ['archived', 'bool'], archivedAt: ['archived_at', 'intnull'], archivedReason: ['archived_reason'], createdAt: ['created_at', 'date'],
  },
  manager_builds: {
    id: ['id'], fileName: ['file_name'], label: ['label'], size: ['size', 'int'], builtAt: ['built_at', 'date'], createdAt: ['created_at', 'date'],
  },
  manager_processes: {
    id: ['id'], label: ['label'], managerName: ['manager_name'], buildId: ['build_id'], maxCharacters: ['max_characters', 'int'],
    pid: ['pid', 'intnull'], startedAt: ['started_at', 'date'], totalRuntimeMs: ['total_runtime_ms', 'int'], runCount: ['run_count', 'int'],
    lastExitAt: ['last_exit_at', 'date'], lastExitCode: ['last_exit_code', 'intnull'], createdAt: ['created_at', 'date'],
  },
  service_servers: {
    id: ['id'], type: ['type'], host: ['host'], port: ['port', 'int'], enabled: ['enabled', 'bool'], note: ['note'],
    createdAt: ['created_at', 'date'],
  },
  game_accounts: {
    id: ['id'], account: ['account'], password: ['password'], hwid: ['hwid'], label: ['label'], description: ['description'],
    serverName: ['server_name'], channelName: ['channel_name'], characterName: ['character_name'],
    isActive: ['is_active', 'bool'], archived: ['archived', 'bool'], archivedAt: ['archived_at', 'intnull'], archivedReason: ['archived_reason'], createdAt: ['created_at', 'date'],
  },
  item_rule_sets: {
    id: ['id'], accountId: ['account_id'], serverName: ['server_name'], characterName: ['character_name'], rules: ['rules', 'json'],
    createdAt: ['created_at', 'date'],
  },
  character_settings: {
    id: ['id'], accountId: ['account_id'], serverName: ['server_name'], characterName: ['character_name'],
    settings: ['settings', 'json'], createdAt: ['created_at', 'date'],
  },
  characters: {
    id: ['id'], accountId: ['account_id'], gameAccountId: ['game_account_id'], serverId: ['server_id'], name: ['name'], proxyId: ['proxy_id'], note: ['note'],
    manager: ['manager'], activeProxyId: ['active_proxy_id'], archived: ['archived', 'bool'], archivedAt: ['archived_at', 'intnull'], archivedReason: ['archived_reason'], createdAt: ['created_at', 'date'],
  },
  groups: {
    id: ['id'], name: ['name'], leaderKey: ['leader_key'], members: ['members', 'json'], policy: ['policy', 'jsonobj'],
    note: ['note'], createdAt: ['created_at', 'date'],
  },
  templates: {
    id: ['id'], name: ['name'], description: ['description'], profile: ['profile'], botPolicy: ['bot_policy'],
    priority: ['priority', 'int'], preconditions: ['preconditions', 'jsonobj'], steps: ['steps', 'json'],
    createdAt: ['created_at', 'date'],
  },
  task_runs: {
    id: ['id'], templateId: ['template_id'], templateName: ['template_name'], groupId: ['group_id'],
    manager: ['manager'], player: ['player'], characterName: ['character_name'], status: ['status'],
    priority: ['priority', 'int'], stepIndex: ['step_index', 'int'], completedSteps: ['completed_steps', 'json'],
    botWasRunning: ['bot_was_running', 'bool'], source: ['source'], error: ['error'],
    recoveryDeadlineAt: ['recovery_deadline_at', 'intnull'], startedAt: ['started_at', 'intnull'],
    finishedAt: ['finished_at', 'intnull'], createdAt: ['created_at', 'date'],
  },
  triggers: {
    id: ['id'], name: ['name'], enabled: ['enabled', 'bool'], scopeType: ['scope_type'],
    groupId: ['group_id'], targets: ['targets', 'json'], eventType: ['event_type'],
    eventConfig: ['event_config', 'jsonobj'], condition: ['condition', 'jsonobj'],
    templateId: ['template_id'], priority: ['priority', 'int'], cooldownSec: ['cooldown_sec', 'int'],
    lastFiredAt: ['last_fired_at', 'intnull'], createdAt: ['created_at', 'date'],
  },
  boss_kills: {
    id: ['id'], name: ['name'], zone: ['zone'], x: ['x'], z: ['z'],
    killedAt: ['killed_at', 'int'], respawnSec: ['respawn_sec', 'int'],
    source: ['source'], observer: ['observer'], createdAt: ['created_at', 'date'],
  },
  registration_sessions: {
    id: ['id'], phase: ['phase'], email: ['email'], account: ['account'], password: ['password'],
    characterName: ['character_name'], nation: ['nation', 'int'], job: ['job'],
    serverId: ['server_id'], manager: ['manager'], proxyId: ['proxy_id'],
    registerProxyId: ['register_proxy_id'], mailProxyId: ['mail_proxy_id'],
    autoCreateInGame: ['auto_create_in_game', 'bool'],
    autoCaptcha: ['auto_captcha', 'bool'],
    captchaAttempts: ['captcha_attempts', 'int'],
    captchaCode: ['captcha_code'],
    verifyUrl: ['verify_url'],
    gameAccountId: ['game_account_id'], error: ['error'], logs: ['logs', 'json'],
    createdAt: ['created_at', 'date'], updatedAt: ['updated_at', 'date'],
  },
};

function convertToDb(type, value) {
  switch (type) {
    case 'date': return toDate(value);
    case 'json': return JSON.stringify(value ?? []);
    case 'jsonobj': return JSON.stringify(value && typeof value === 'object' ? value : {});
    case 'bool': return !!value;
    default: return value === undefined ? null : value;
  }
}

function convertFromDb(type, value) {
  switch (type) {
    case 'date': return fromDate(value);
    case 'json': try { return JSON.parse(value || '[]'); } catch { return []; }
    case 'jsonobj': try { const v = JSON.parse(value || '{}'); return v && typeof v === 'object' ? v : {}; } catch { return {}; }
    case 'bool': return toBool(value);
    case 'int': return Number(value);
    case 'intnull': return toIntOrNull(value);
    default: return value ?? null;
  }
}

// Yalnızca nesnede bulunan alanları kolonlara çevirir (kısmi güncelleme için).
function toRow(table, entity) {
  const row = {};
  for (const [key, [column, type]] of Object.entries(SCHEMAS[table])) {
    if (entity[key] !== undefined) row[column] = convertToDb(type, entity[key]);
  }
  if (table === 'proxies' && entity.lastTest !== undefined) {
    const test = entity.lastTest;
    row.last_test_ok = test ? !!test.ok : null;
    row.last_test_ms = test?.ms ?? null;
    row.last_test_status = test?.status ?? null;
    row.last_test_error = test?.error ? String(test.error).slice(0, 255) : null;
    row.last_test_target = test?.target ? String(test.target).slice(0, 255) : null;
    row.last_test_at = toDate(test?.at ?? null);
  }
  return row;
}

function fromRow(table, row) {
  const entity = {};
  for (const [key, [column, type]] of Object.entries(SCHEMAS[table])) entity[key] = convertFromDb(type, row[column]);
  if (table === 'proxies') {
    entity.lastTest = row.last_test_at
      ? {
        ok: toBool(row.last_test_ok),
        ms: toIntOrNull(row.last_test_ms),
        status: toIntOrNull(row.last_test_status),
        error: row.last_test_error || null,
        target: row.last_test_target || null,
        at: fromDate(row.last_test_at),
      }
      : null;
  }
  return entity;
}

// ------------------------------------------------------------------ SQLite yardımcıları

const { openDatabase } = require('./database');

// node:sqlite yalnızca sayı / metin / null / bigint / Buffer bağlar: tarih -> epoch ms, mantıksal -> 0/1
function bindValue(value) {
  if (value === undefined || value === null) return null;
  if (value instanceof Date) return value.getTime();
  if (typeof value === 'boolean') return value ? 1 : 0;
  return value;
}

// SQLite kısıt hataları, API'nin tanıdığı kodlara çevrilir (409 / 400 yanıtları için)
function translateError(err) {
  if (err?.code === 'ERR_SQLITE_ERROR') {
    if (err.errcode === 2067 || err.errcode === 1555) err.code = 'SQLITE_CONSTRAINT_UNIQUE';
    else if (err.errcode === 787) err.code = 'SQLITE_CONSTRAINT_FOREIGNKEY';
  }
  return err;
}

// ------------------------------------------------------------------ Depo

class Repository {
  constructor(db) {
    this.db = db;
    this.statements = new Map();
    this.cache = {
      servers: new Map(), proxies: new Map(), characters: new Map(),
      manager_builds: new Map(), manager_processes: new Map(), game_accounts: new Map(), service_servers: new Map(),
      item_rule_sets: new Map(), character_settings: new Map(), groups: new Map(), templates: new Map(), task_runs: new Map(), triggers: new Map(), boss_kills: new Map(), registration_sessions: new Map(),
    };
  }

  // Dosyayı açar (yoksa şemayla oluşturur) ve tüm kayıtları belleğe alır
  static open(file) {
    const repo = new Repository(openDatabase(file));
    for (const table of Object.keys(repo.cache)) {
      for (const row of repo.all(`SELECT * FROM ${table}`)) repo.cache[table].set(row.id, fromRow(table, row));
    }
    return repo;
  }

  close() {
    this.db.close();
  }

  // ---- SQL (hazır ifadeler önbelleğe alınır)

  prepare(sql) {
    let statement = this.statements.get(sql);
    if (!statement) {
      statement = this.db.prepare(sql);
      this.statements.set(sql, statement);
    }
    return statement;
  }

  run(sql, params = []) {
    try {
      return this.prepare(sql).run(...params.map(bindValue));
    } catch (err) {
      throw translateError(err);
    }
  }

  all(sql, params = []) {
    return this.prepare(sql).all(...params.map(bindValue));
  }

  get(sql, params = []) {
    return this.prepare(sql).get(...params.map(bindValue));
  }

  // İşlem: hata olursa geri alınır
  transaction(work) {
    this.db.exec('BEGIN');
    try {
      const result = work();
      this.db.exec('COMMIT');
      return result;
    } catch (err) {
      this.db.exec('ROLLBACK');
      throw err;
    }
  }

  // ---- Genel CRUD

  list(table) {
    return [...this.cache[table].values()];
  }

  find(table, id) {
    return (id && this.cache[table].get(id)) || null;
  }

  async insert(table, entity) {
    return this.insertSync(table, entity);
  }

  insertSync(table, entity) {
    const now = Date.now();
    const record = { id: crypto.randomUUID(), createdAt: now, ...entity };
    const row = { ...toRow(table, record), updated_at: new Date(now) };
    const columns = Object.keys(row);
    this.run(`INSERT INTO ${table} (${columns.join(', ')}) VALUES (${columns.map(() => '?').join(', ')})`, columns.map((c) => row[c]));
    const stored = fromRow(table, row);
    this.cache[table].set(record.id, stored);
    return stored;
  }

  async update(table, id, patch) {
    const entity = this.find(table, id);
    if (!entity) return null;
    const row = toRow(table, patch);
    const columns = Object.keys(row);
    if (columns.length > 0) {
      this.run(`UPDATE ${table} SET ${columns.map((c) => `${c} = ?`).join(', ')}, updated_at = ? WHERE id = ?`,
        [...columns.map((c) => row[c]), new Date(), id]);
    }
    // Bellekteki nesne yerinde güncellenir (referanslar geçerli kalır).
    Object.assign(entity, fromRow(table, { ...toRow(table, entity), ...row }));
    return entity;
  }

  async remove(table, id) {
    this.run(`DELETE FROM ${table} WHERE id = ?`, [id]);
    this.cache[table].delete(id);
  }

  // ---- Sunucular

  servers() { return this.list('servers'); }
  findServer(id) { return this.find('servers', id); }
  findServerByName(name) {
    const lower = String(name || '').toLowerCase();
    return this.servers().find((s) => s.name.toLowerCase() === lower) || null;
  }
  createServer(data) { return this.insert('servers', data); }
  updateServer(id, patch) { return this.update('servers', id, patch); }
  deleteServer(id) { return this.remove('servers', id); }

  // ---- Proxyler

  proxies() { return this.list('proxies'); }
  findProxy(id) { return this.find('proxies', id); }
  createProxy(data) { return this.insert('proxies', data); }
  async createProxies(list) {
    const created = [];
    try {
      this.transaction(() => {
        for (const data of list) created.push(this.insertSync('proxies', data));
      });
    } catch (err) {
      for (const p of created) this.cache.proxies.delete(p.id);
      throw err;
    }
    return created;
  }
  updateProxy(id, patch) { return this.update('proxies', id, patch); }
  async deleteProxy(id) {
    await this.remove('proxies', id);
    // FK: ON DELETE SET NULL
    for (const c of this.characters()) {
      if (c.proxyId === id) c.proxyId = null;
      if (c.activeProxyId === id) c.activeProxyId = null;
    }
  }

  // ---- Karakterler

  characters() { return this.list('characters'); }
  findCharacter(id) { return this.find('characters', id); }
  // Manager'da yüklü (çalışan) karakter
  findLoadedCharacter(manager, name) {
    return this.characters().find((c) => c.manager === manager && c.name === name) || null;
  }
  findCharacterOnServer(serverId, name) {
    const lower = String(name || '').toLowerCase();
    return this.characters().find((c) => c.serverId === serverId && c.name.toLowerCase() === lower) || null;
  }
  createCharacter(data) { return this.insert('characters', data); }

  // ---- Oyun giriş hesapları

  gameAccounts() { return this.list('game_accounts'); }
  findGameAccount(id) { return this.find('game_accounts', id); }
  findGameAccountBy(field, value) {
    const lower = String(value || '').toLowerCase();
    return this.gameAccounts().find((g) => g[field].toLowerCase() === lower) || null;
  }
  // Önbellek değil doğrudan veritabanı sorgulanır (kolonlar NOCASE: büyük/küçük harf duyarsız)
  async gameAccountTaken(field, value, exceptId = null) {
    if (field !== 'hwid' && field !== 'account') throw new Error(`Geçersiz alan: ${field}`);
    const row = exceptId
      ? this.get(`SELECT id FROM game_accounts WHERE ${field} = ? AND id <> ? LIMIT 1`, [value, exceptId])
      : this.get(`SELECT id FROM game_accounts WHERE ${field} = ? LIMIT 1`, [value]);
    return !!row;
  }
  createGameAccount(data) { return this.insert('game_accounts', data); }
  updateGameAccount(id, patch) { return this.update('game_accounts', id, patch); }
  async deleteGameAccount(id) {
    await this.remove('game_accounts', id);
    // FK: ON DELETE SET NULL
    for (const c of this.characters()) if (c.gameAccountId === id) c.gameAccountId = null;
  }

  // ---- Yardımcı sunucular (X3 / Captcha)

  serviceServers() { return this.list('service_servers'); }
  findServiceServer(id) { return this.find('service_servers', id); }
  createServiceServer(data) { return this.insert('service_servers', data); }
  updateServiceServer(id, patch) { return this.update('service_servers', id, patch); }
  deleteServiceServer(id) { return this.remove('service_servers', id); }

  // ---- Eşya kuralları (karakter başına set: sunucu + oyundaki karakter adı)

  itemRuleSets() { return this.list('item_rule_sets'); }
  findItemRuleSet(id) { return this.find('item_rule_sets', id); }
  findItemRuleSetFor(serverName, characterName) {
    const server = String(serverName || '').toLowerCase();
    const name = String(characterName || '').toLowerCase();
    return this.itemRuleSets().find((s) => s.serverName.toLowerCase() === server && s.characterName.toLowerCase() === name) || null;
  }
  createItemRuleSet(data) { return this.insert('item_rule_sets', data); }
  updateItemRuleSet(id, patch) { return this.update('item_rule_sets', id, patch); }
  deleteItemRuleSet(id) { return this.remove('item_rule_sets', id); }

  // ---- Karakter otomasyon ayarları (sunucu + karakter adı başına tek kayıt)

  findCharacterSettingsFor(serverName, characterName) {
    const server = String(serverName || '').toLowerCase();
    const name = String(characterName || '').toLowerCase();
    return this.list('character_settings').find((s) => s.serverName.toLowerCase() === server && s.characterName.toLowerCase() === name) || null;
  }
  createCharacterSettings(data) { return this.insert('character_settings', data); }
  updateCharacterSettings(id, patch) { return this.update('character_settings', id, patch); }

  // ---- Manager sürümleri ve süreçleri

  builds() { return this.list('manager_builds'); }
  findBuild(id) { return this.find('manager_builds', id); }
  createBuild(data) { return this.insert('manager_builds', data); }
  updateBuild(id, patch) { return this.update('manager_builds', id, patch); }

  processes() { return this.list('manager_processes'); }
  findProcess(id) { return this.find('manager_processes', id); }
  findProcessByManager(name) { return this.processes().find((p) => p.managerName === name) || null; }
  createProcess(data) { return this.insert('manager_processes', data); }
  updateProcess(id, patch) { return this.update('manager_processes', id, patch); }
  deleteProcess(id) { return this.remove('manager_processes', id); }
  updateCharacter(id, patch) { return this.update('characters', id, patch); }
  deleteCharacter(id) { return this.remove('characters', id); }

  // ---- Parti / Filo grupları

  groups() { return this.list('groups'); }
  findGroup(id) { return this.find('groups', id); }
  findGroupByName(name) {
    const q = String(name || '').trim().toLowerCase();
    return this.groups().find((g) => g.name.toLowerCase() === q) || null;
  }
  createGroup(data) { return this.insert('groups', data); }
  updateGroup(id, patch) { return this.update('groups', id, patch); }
  deleteGroup(id) { return this.remove('groups', id); }

  // ---- Dinamik şablonlar

  templates() { return this.list('templates'); }
  findTemplate(id) { return this.find('templates', id); }
  findTemplateByName(name) {
    const q = String(name || '').trim().toLowerCase();
    return this.templates().find((t) => t.name.toLowerCase() === q) || null;
  }
  createTemplate(data) { return this.insert('templates', data); }
  updateTemplate(id, patch) { return this.update('templates', id, patch); }
  deleteTemplate(id) { return this.remove('templates', id); }

  // ---- Şablon çalıştırma / kuyruk / kurtarma kayıtları

  taskRuns() { return this.list('task_runs'); }
  findTaskRun(id) { return this.find('task_runs', id); }
  createTaskRun(data) { return this.insert('task_runs', data); }
  updateTaskRun(id, patch) { return this.update('task_runs', id, patch); }
  deleteTaskRun(id) { return this.remove('task_runs', id); }

  // ---- Arka plan olay tetikleyicileri

  triggers() { return this.list('triggers'); }
  findTrigger(id) { return this.find('triggers', id); }
  findTriggerByName(name) {
    const q = String(name || '').trim().toLowerCase();
    return this.triggers().find((t) => t.name.toLowerCase() === q) || null;
  }
  createTrigger(data) { return this.insert('triggers', data); }
  updateTrigger(id, patch) { return this.update('triggers', id, patch); }
  deleteTrigger(id) { return this.remove('triggers', id); }

  // ---- Boss respawn kayıtları

  bossKills() { return this.list('boss_kills'); }
  findBossKill(id) { return this.find('boss_kills', id); }
  createBossKill(data) { return this.insert('boss_kills', data); }
  deleteBossKill(id) { return this.remove('boss_kills', id); }

  // ---- Kalıcı kayıt oturumları

  registrationSessions() { return this.list('registration_sessions'); }
  findRegistrationSession(id) { return this.find('registration_sessions', id); }
  createRegistrationSession(data) { return this.insert('registration_sessions', data); }
  updateRegistrationSession(id, patch) { return this.update('registration_sessions', id, patch); }
  deleteRegistrationSession(id) { return this.remove('registration_sessions', id); }
}

module.exports = { Repository, PERMISSIONS };
