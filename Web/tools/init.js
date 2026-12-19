'use strict';

// Tek komutluk ilk kurulum betiği: `npm run init` (veya `node tools/init.js`)
// - Eksik config.json, runtime klasörleri, ko_manager.sqlite, data_1298/npc_positions.json ve varsayılan Data.db oluşturur.
// - Mevcut verilerin üzerine asla yazmaz.

const fs = require('fs');
const path = require('path');
const { ensureDefaultConfig, ensureRuntimeEnvironment } = require('../lib/bootstrap');
const { openDatabase } = require('../lib/database');

const ROOT = path.resolve(__dirname, '..');
const CONFIG_PATH = path.join(ROOT, 'config.json');

const configCreated = ensureDefaultConfig(CONFIG_PATH);
const config = JSON.parse(fs.readFileSync(CONFIG_PATH, 'utf8'));
const env = ensureRuntimeEnvironment({ rootDir: ROOT, configPath: null, config });

const dbExisted = fs.existsSync(env.dbFile);
const db = openDatabase(env.dbFile);
db.close();

console.log('[init] Ortam hazır:');
if (configCreated) console.log(`  + Oluşturuldu: ${CONFIG_PATH} (rastgele managerKey üretildi)`);
for (const item of env.created) console.log(`  + Oluşturuldu: ${item}`);
if (!dbExisted) console.log(`  + Oluşturuldu: ${env.dbFile}`);
if (!configCreated && env.created.length === 0 && dbExisted) {
  console.log('  (Tüm gerekli dosya ve klasörler zaten mevcut)');
}
console.log('[init] Sunucuyu başlatmak için: npm start');
