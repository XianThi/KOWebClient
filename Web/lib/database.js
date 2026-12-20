'use strict';

// SQLite veritabanı (Node.js yerleşik node:sqlite; ayrı sunucu / paket gerekmez). Tek dosya: config.json > database.filename.
// Şema açılışta CREATE TABLE IF NOT EXISTS ile uygulanır (ayrı migration yok); tarihler epoch ms, mantıksal alanlar 0/1 saklanır.
// Ad alanları büyük/küçük harf duyarsız benzersizdir (COLLATE NOCASE).

const fs = require('fs');
const path = require('path');

// node:sqlite yüklenirken basılan "deneysel özellik" uyarısı gizlenir (diğer uyarılar aynen geçer)
const emitWarning = process.emitWarning;
process.emitWarning = function filtered(warning, ...rest) {
  if (String(warning?.message ?? warning).includes('SQLite is an experimental feature')) return;
  return emitWarning.call(process, warning, ...rest);
};
const { DatabaseSync } = require('node:sqlite');

const SCHEMA_VERSION = 10; // 10: registration_sessions otomatik CAPTCHA alanları (auto_captcha, captcha_attempts, captcha_code)

const SCHEMA = `
CREATE TABLE IF NOT EXISTS servers (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL COLLATE NOCASE UNIQUE,
  login_host TEXT NOT NULL,
  login_port INTEGER NOT NULL,
  game_host TEXT NOT NULL DEFAULT '',
  game_port INTEGER NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1,
  note TEXT NOT NULL DEFAULT '',
  config TEXT NOT NULL DEFAULT '{}',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS proxies (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  type TEXT NOT NULL DEFAULT 'socks5' CHECK (type IN ('socks5', 'http', 'socks4', 'warp')),
  host TEXT NOT NULL,
  port INTEGER NOT NULL,
  username TEXT NOT NULL DEFAULT '',
  password TEXT NOT NULL DEFAULT '',
  max_uses INTEGER NOT NULL DEFAULT 0,
  enabled INTEGER NOT NULL DEFAULT 1,
  note TEXT NOT NULL DEFAULT '',
  warp_config TEXT NOT NULL DEFAULT '{}',
  last_test_ok INTEGER NULL,
  last_test_ms INTEGER NULL,
  last_test_status INTEGER NULL,
  last_test_error TEXT NULL,
  last_test_target TEXT NULL,
  last_test_at INTEGER NULL,
  archived INTEGER NOT NULL DEFAULT 0,
  archived_at INTEGER NULL,
  archived_reason TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS proxies_host_port_index ON proxies (host, port);
CREATE TABLE IF NOT EXISTS game_accounts (
  id TEXT PRIMARY KEY,
  account TEXT NOT NULL COLLATE NOCASE UNIQUE,
  password TEXT NOT NULL,
  hwid TEXT NOT NULL COLLATE NOCASE UNIQUE,
  label TEXT NOT NULL DEFAULT '',
  description TEXT NOT NULL DEFAULT '',
  is_active INTEGER NOT NULL DEFAULT 1,
  server_name TEXT NOT NULL DEFAULT '',
  channel_name TEXT NOT NULL DEFAULT '',
  character_name TEXT NOT NULL DEFAULT '',
  archived INTEGER NOT NULL DEFAULT 0,
  archived_at INTEGER NULL,
  archived_reason TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS characters (
  id TEXT PRIMARY KEY,
  account_id TEXT NULL,
  server_id TEXT NULL REFERENCES servers(id) ON DELETE RESTRICT,
  name TEXT NOT NULL DEFAULT '' COLLATE NOCASE,
  proxy_id TEXT NULL REFERENCES proxies(id) ON DELETE SET NULL,
  note TEXT NOT NULL DEFAULT '',
  manager TEXT NULL,
  active_proxy_id TEXT NULL REFERENCES proxies(id) ON DELETE SET NULL,
  game_account_id TEXT NULL REFERENCES game_accounts(id) ON DELETE SET NULL,
  archived INTEGER NOT NULL DEFAULT 0,
  archived_at INTEGER NULL,
  archived_reason TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  UNIQUE (manager, name)
);
CREATE INDEX IF NOT EXISTS characters_account_id_index ON characters (account_id);
CREATE INDEX IF NOT EXISTS characters_server_id_index ON characters (server_id);
CREATE INDEX IF NOT EXISTS characters_game_account_id_index ON characters (game_account_id);
CREATE TABLE IF NOT EXISTS manager_builds (
  id TEXT PRIMARY KEY,
  file_name TEXT NOT NULL,
  label TEXT NULL,
  size INTEGER NOT NULL,
  built_at INTEGER NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS manager_processes (
  id TEXT PRIMARY KEY,
  label TEXT NOT NULL DEFAULT '',
  manager_name TEXT NOT NULL UNIQUE,
  build_id TEXT NOT NULL REFERENCES manager_builds(id) ON DELETE RESTRICT,
  max_characters INTEGER NOT NULL DEFAULT 8,
  pid INTEGER NULL,
  started_at INTEGER NULL,
  total_runtime_ms INTEGER NOT NULL DEFAULT 0,
  run_count INTEGER NOT NULL DEFAULT 0,
  last_exit_at INTEGER NULL,
  last_exit_code INTEGER NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS service_servers (
  id TEXT PRIMARY KEY,
  type TEXT NOT NULL CHECK (type IN ('x3', 'captcha')),
  host TEXT NOT NULL,
  port INTEGER NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1,
  note TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  UNIQUE (type, host, port)
);
CREATE TABLE IF NOT EXISTS item_rule_sets (
  id TEXT PRIMARY KEY,
  account_id TEXT NULL,
  server_name TEXT NOT NULL COLLATE NOCASE,
  character_name TEXT NOT NULL COLLATE NOCASE,
  rules TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  UNIQUE (server_name, character_name)
);
CREATE INDEX IF NOT EXISTS item_rule_sets_account_id_index ON item_rule_sets (account_id);
CREATE TABLE IF NOT EXISTS character_settings (
  id TEXT PRIMARY KEY,
  account_id TEXT NULL,
  server_name TEXT NOT NULL COLLATE NOCASE,
  character_name TEXT NOT NULL COLLATE NOCASE,
  settings TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  UNIQUE (server_name, character_name)
);
CREATE INDEX IF NOT EXISTS character_settings_account_id_index ON character_settings (account_id);
CREATE TABLE IF NOT EXISTS groups (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL COLLATE NOCASE UNIQUE,
  leader_key TEXT NOT NULL DEFAULT '',
  members TEXT NOT NULL DEFAULT '[]',
  policy TEXT NOT NULL DEFAULT '{}',
  note TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS templates (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL COLLATE NOCASE UNIQUE,
  description TEXT NOT NULL DEFAULT '',
  profile TEXT NOT NULL DEFAULT 'any',
  bot_policy TEXT NOT NULL DEFAULT 'pause_resume',
  priority INTEGER NOT NULL DEFAULT 50,
  preconditions TEXT NOT NULL DEFAULT '{}',
  steps TEXT NOT NULL DEFAULT '[]',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS task_runs (
  id TEXT PRIMARY KEY,
  template_id TEXT NOT NULL,
  template_name TEXT NOT NULL DEFAULT '',
  group_id TEXT NOT NULL DEFAULT '',
  manager TEXT NOT NULL,
  player TEXT NOT NULL,
  character_name TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL DEFAULT 'queued',
  priority INTEGER NOT NULL DEFAULT 50,
  step_index INTEGER NOT NULL DEFAULT 0,
  completed_steps TEXT NOT NULL DEFAULT '[]',
  bot_was_running INTEGER NOT NULL DEFAULT 0,
  source TEXT NOT NULL DEFAULT 'manual',
  error TEXT NOT NULL DEFAULT '',
  recovery_deadline_at INTEGER NULL,
  started_at INTEGER NULL,
  finished_at INTEGER NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS task_runs_char_idx ON task_runs (manager, player);
CREATE INDEX IF NOT EXISTS task_runs_status_idx ON task_runs (status);
CREATE TABLE IF NOT EXISTS triggers (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL COLLATE NOCASE UNIQUE,
  enabled INTEGER NOT NULL DEFAULT 1,
  scope_type TEXT NOT NULL DEFAULT 'all',
  group_id TEXT NOT NULL DEFAULT '',
  targets TEXT NOT NULL DEFAULT '[]',
  event_type TEXT NOT NULL DEFAULT 'item_gained',
  event_config TEXT NOT NULL DEFAULT '{}',
  condition TEXT NOT NULL DEFAULT '{}',
  template_id TEXT NOT NULL DEFAULT '',
  priority INTEGER NOT NULL DEFAULT 60,
  cooldown_sec INTEGER NOT NULL DEFAULT 60,
  last_fired_at INTEGER NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS boss_kills (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  zone TEXT NOT NULL DEFAULT '',
  x REAL NOT NULL DEFAULT 0,
  z REAL NOT NULL DEFAULT 0,
  killed_at INTEGER NOT NULL,
  respawn_sec INTEGER NOT NULL,
  source TEXT NOT NULL DEFAULT 'auto',
  observer TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS boss_kills_killed_at_idx ON boss_kills (killed_at);
CREATE TABLE IF NOT EXISTS registration_sessions (
  id TEXT PRIMARY KEY,
  phase TEXT NOT NULL DEFAULT 'awaiting_captcha',
  email TEXT NOT NULL DEFAULT '',
  account TEXT NOT NULL DEFAULT '',
  password TEXT NOT NULL DEFAULT '',
  character_name TEXT NOT NULL DEFAULT '',
  nation INTEGER NOT NULL DEFAULT 1,
  job TEXT NOT NULL DEFAULT 'warrior',
  server_id TEXT NOT NULL DEFAULT '',
  manager TEXT NOT NULL DEFAULT '',
  proxy_id TEXT NOT NULL DEFAULT '',
  register_proxy_id TEXT NOT NULL DEFAULT '',
  mail_proxy_id TEXT NOT NULL DEFAULT '',
  auto_create_in_game INTEGER NOT NULL DEFAULT 0,
  auto_captcha INTEGER NOT NULL DEFAULT 0,
  captcha_attempts INTEGER NOT NULL DEFAULT 0,
  captcha_code TEXT NOT NULL DEFAULT '',
  verify_url TEXT NOT NULL DEFAULT '',
  game_account_id TEXT NOT NULL DEFAULT '',
  error TEXT NOT NULL DEFAULT '',
  logs TEXT NOT NULL DEFAULT '[]',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
`;

// Tablolar (yabancı anahtar sırasıyla: önce bağımsız tablolar)
const TABLES = ['servers', 'proxies', 'game_accounts', 'characters', 'manager_builds', 'manager_processes',
  'service_servers', 'item_rule_sets', 'character_settings', 'groups', 'templates', 'task_runs', 'triggers', 'boss_kills', 'registration_sessions'];

// Dosyayı açar (yoksa oluşturur) ve şemayı uygular
function openDatabase(file) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  const db = new DatabaseSync(file);
  db.exec('PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA foreign_keys = ON; PRAGMA busy_timeout = 5000;');
  db.exec(SCHEMA);
  // Mevcut veritabanları için hafif sütun / kısıt yükseltmesi
  const serverCols = new Set(db.prepare('PRAGMA table_info(servers)').all().map((c) => c.name));
  if (!serverCols.has('config')) db.exec("ALTER TABLE servers ADD COLUMN config TEXT NOT NULL DEFAULT '{}'");
  const gaCols = new Set(db.prepare('PRAGMA table_info(game_accounts)').all().map((c) => c.name));
  if (!gaCols.has('archived')) db.exec('ALTER TABLE game_accounts ADD COLUMN archived INTEGER NOT NULL DEFAULT 0');
  if (!gaCols.has('archived_at')) db.exec('ALTER TABLE game_accounts ADD COLUMN archived_at INTEGER NULL');
  if (!gaCols.has('archived_reason')) db.exec("ALTER TABLE game_accounts ADD COLUMN archived_reason TEXT NOT NULL DEFAULT ''");
  const chCols = new Set(db.prepare('PRAGMA table_info(characters)').all().map((c) => c.name));
  if (!chCols.has('archived')) db.exec('ALTER TABLE characters ADD COLUMN archived INTEGER NOT NULL DEFAULT 0');
  if (!chCols.has('archived_at')) db.exec('ALTER TABLE characters ADD COLUMN archived_at INTEGER NULL');
  if (!chCols.has('archived_reason')) db.exec("ALTER TABLE characters ADD COLUMN archived_reason TEXT NOT NULL DEFAULT ''");
  const regCols = new Set(db.prepare('PRAGMA table_info(registration_sessions)').all().map((c) => c.name));
  if (!regCols.has('register_proxy_id')) db.exec("ALTER TABLE registration_sessions ADD COLUMN register_proxy_id TEXT NOT NULL DEFAULT ''");
  if (!regCols.has('mail_proxy_id')) db.exec("ALTER TABLE registration_sessions ADD COLUMN mail_proxy_id TEXT NOT NULL DEFAULT ''");
  if (!regCols.has('auto_captcha')) db.exec('ALTER TABLE registration_sessions ADD COLUMN auto_captcha INTEGER NOT NULL DEFAULT 0');
  if (!regCols.has('captcha_attempts')) db.exec('ALTER TABLE registration_sessions ADD COLUMN captcha_attempts INTEGER NOT NULL DEFAULT 0');
  if (!regCols.has('captcha_code')) db.exec("ALTER TABLE registration_sessions ADD COLUMN captcha_code TEXT NOT NULL DEFAULT ''");
  const proxyTable = db.prepare("SELECT sql FROM sqlite_master WHERE type = 'table' AND name = 'proxies'").get();
  const proxyCols = new Set(db.prepare('PRAGMA table_info(proxies)').all().map((c) => c.name));
  if (proxyTable?.sql && (!proxyTable.sql.includes("'warp'") || !proxyCols.has('warp_config'))) {
    const warpSelect = proxyCols.has('warp_config') ? 'warp_config' : "'{}'";
    db.exec('PRAGMA foreign_keys = OFF;');
    db.exec('BEGIN;');
    try {
      db.exec(`
        CREATE TABLE proxies_migrated (
          id TEXT PRIMARY KEY,
          name TEXT NOT NULL,
          type TEXT NOT NULL DEFAULT 'socks5' CHECK (type IN ('socks5', 'http', 'socks4', 'warp')),
          host TEXT NOT NULL,
          port INTEGER NOT NULL,
          username TEXT NOT NULL DEFAULT '',
          password TEXT NOT NULL DEFAULT '',
          max_uses INTEGER NOT NULL DEFAULT 0,
          enabled INTEGER NOT NULL DEFAULT 1,
          note TEXT NOT NULL DEFAULT '',
          warp_config TEXT NOT NULL DEFAULT '{}',
          last_test_ok INTEGER NULL,
          last_test_ms INTEGER NULL,
          last_test_status INTEGER NULL,
          last_test_error TEXT NULL,
          last_test_target TEXT NULL,
          last_test_at INTEGER NULL,
          created_at INTEGER NOT NULL,
          updated_at INTEGER NOT NULL
        );
        INSERT INTO proxies_migrated (
          id, name, type, host, port, username, password, max_uses, enabled, note, warp_config,
          last_test_ok, last_test_ms, last_test_status, last_test_error, last_test_target, last_test_at,
          created_at, updated_at
        )
        SELECT
          id, name, type, host, port, username, password, max_uses, enabled, note, ${warpSelect},
          last_test_ok, last_test_ms, last_test_status, last_test_error, last_test_target, last_test_at,
          created_at, updated_at
        FROM proxies;
        DROP TABLE proxies;
        ALTER TABLE proxies_migrated RENAME TO proxies;
        CREATE INDEX IF NOT EXISTS proxies_host_port_index ON proxies (host, port);
      `);
      db.exec('COMMIT;');
    } catch (err) {
      db.exec('ROLLBACK;');
      throw err;
    } finally {
      db.exec('PRAGMA foreign_keys = ON;');
    }
  }
  const pxColsAfter = new Set(db.prepare('PRAGMA table_info(proxies)').all().map((c) => c.name));
  if (!pxColsAfter.has('archived')) db.exec('ALTER TABLE proxies ADD COLUMN archived INTEGER NOT NULL DEFAULT 0');
  if (!pxColsAfter.has('archived_at')) db.exec('ALTER TABLE proxies ADD COLUMN archived_at INTEGER NULL');
  if (!pxColsAfter.has('archived_reason')) db.exec("ALTER TABLE proxies ADD COLUMN archived_reason TEXT NOT NULL DEFAULT ''");
  db.exec(`PRAGMA user_version = ${SCHEMA_VERSION}`);
  return db;
}

module.exports = { openDatabase, TABLES, SCHEMA_VERSION };
