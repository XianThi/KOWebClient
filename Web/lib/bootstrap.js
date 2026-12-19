'use strict';

// İlk Çalıştırma / Otomatik Ortam Hazırlığı (Bootstrap):
// - Repodan temiz çekildiğinde .gitignore yüzünden eksik olan klasörleri, config.json'ı,
//   data_1298/npc_positions.json'ı ve (yoksa) varsayılan/minimal Data.db SQLite dosyasını oluşturur.
// - Mevcut dosyalara asla dokunmaz (yalnızca yoksa oluşturur).

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

const emitWarning = process.emitWarning;
process.emitWarning = (warning, ...rest) => (String(warning).includes('SQLite') ? undefined : emitWarning.call(process, warning, ...rest));
const { DatabaseSync } = require('node:sqlite');
process.emitWarning = emitWarning;

const DEFAULT_CONFIG_TEMPLATE = () => ({
  host: '0.0.0.0',
  port: 8080,
  managerKey: crypto.randomBytes(16).toString('hex'),
  database: {
    filename: 'data/ko_manager.sqlite',
  },
  proxyTestUrl: 'https://www.google.com.tr',
  managers: {
    sourceExe: '../Manager/Bin/Win32/Release/Manager.exe',
    dataDir: 'managers',
    dataDb: '../Data.db',
    bakesDir: 'public/levelbakes',
  },
  commandTimeoutMs: 15000,
  logHistory: 500,
});

function ensureDefaultConfig(configPath) {
  if (fs.existsSync(configPath)) return false;
  fs.mkdirSync(path.dirname(configPath), { recursive: true });
  fs.writeFileSync(configPath, `${JSON.stringify(DEFAULT_CONFIG_TEMPLATE(), null, 2)}\n`, 'utf8');
  return true;
}

function buildMinimalDataDbSchema() {
  const shopCols = Array.from({ length: 24 }, (_, i) => `item_${String(i + 1).padStart(2, '0')} INTEGER NOT NULL DEFAULT 0`).join(', ');
  return `
    CREATE TABLE IF NOT EXISTS Nation (NationID INTEGER PRIMARY KEY, NationName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS ClassBase (BaseID INTEGER PRIMARY KEY, ClassName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS EquipmentSlot (SlotID INTEGER PRIMARY KEY, SlotName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS NpcPositionType (TypeId INTEGER PRIMARY KEY, TypeName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS ZoneInfo (ZoneID INTEGER PRIMARY KEY, ZoneName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS WarpInfo (WarpId INTEGER PRIMARY KEY, WarpName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS Texts_us (dwID INTEGER PRIMARY KEY, szText TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS mob_us (dwID INTEGER PRIMARY KEY, szName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS NPC_us (dwID INTEGER PRIMARY KEY, szName TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS ItemConsumable (ItemID INTEGER PRIMARY KEY, Consumable INTEGER NOT NULL DEFAULT 0);
    CREATE TABLE IF NOT EXISTS Item_Org_us (
      dwID INTEGER PRIMARY KEY, byExtIndex INTEGER NOT NULL DEFAULT 0, szName TEXT NOT NULL DEFAULT '',
      byKind INTEGER NOT NULL DEFAULT 0, byAttachPoint INTEGER NOT NULL DEFAULT -1,
      byNeedRace INTEGER NOT NULL DEFAULT 0, byNeedClass INTEGER NOT NULL DEFAULT 0,
      c015 INTEGER NOT NULL DEFAULT 0, siAttackInterval INTEGER NOT NULL DEFAULT 0,
      siAttackRange INTEGER NOT NULL DEFAULT 0, siMaxDurability INTEGER NOT NULL DEFAULT 0,
      iPrice INTEGER NOT NULL DEFAULT 0, bySellingGroup INTEGER NOT NULL DEFAULT 0,
      c022 INTEGER NOT NULL DEFAULT 0, byContable INTEGER NOT NULL DEFAULT 0,
      cNeedLevel INTEGER NOT NULL DEFAULT 0, byNeedRank INTEGER NOT NULL DEFAULT 0,
      byNeedTitle INTEGER NOT NULL DEFAULT 0, byNeedStrength INTEGER NOT NULL DEFAULT 0,
      byNeedStamina INTEGER NOT NULL DEFAULT 0, byNeedDexterity INTEGER NOT NULL DEFAULT 0,
      byNeedInteli INTEGER NOT NULL DEFAULT 0, byNeedMagicAttack INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS Item_Ext_0_us (
      dwID INTEGER PRIMARY KEY, szHeader TEXT NOT NULL DEFAULT '', dwBaseID INTEGER NOT NULL DEFAULT 0,
      byMagicOrRare INTEGER NOT NULL DEFAULT 0, c008 INTEGER NOT NULL DEFAULT 0,
      siMaxDurability INTEGER NOT NULL DEFAULT 0, siPriceMultiply INTEGER NOT NULL DEFAULT 1,
      c014 INTEGER NOT NULL DEFAULT 0, c021 INTEGER NOT NULL DEFAULT 0, c022 INTEGER NOT NULL DEFAULT 0,
      c023 INTEGER NOT NULL DEFAULT 0, c024 INTEGER NOT NULL DEFAULT 0,
      c030 INTEGER NOT NULL DEFAULT 0, c031 INTEGER NOT NULL DEFAULT 0, c032 INTEGER NOT NULL DEFAULT 0,
      c033 INTEGER NOT NULL DEFAULT 0, c034 INTEGER NOT NULL DEFAULT 0, c035 INTEGER NOT NULL DEFAULT 0,
      c036 INTEGER NOT NULL DEFAULT 0, c037 INTEGER NOT NULL DEFAULT 0, c038 INTEGER NOT NULL DEFAULT 0,
      c039 INTEGER NOT NULL DEFAULT 0, c040 INTEGER NOT NULL DEFAULT 0, c041 INTEGER NOT NULL DEFAULT 0,
      c042 INTEGER NOT NULL DEFAULT 0, ext_upgrade_raw INTEGER NOT NULL DEFAULT 0,
      siNeedLevel INTEGER NOT NULL DEFAULT 0, siNeedRank INTEGER NOT NULL DEFAULT 0,
      siNeedTitle INTEGER NOT NULL DEFAULT 0, siNeedStrength INTEGER NOT NULL DEFAULT 0,
      siNeedStamina INTEGER NOT NULL DEFAULT 0, siNeedDexterity INTEGER NOT NULL DEFAULT 0,
      siNeedInteli INTEGER NOT NULL DEFAULT 0, siNeedMagicAttack INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS itemsell_table (rowId INTEGER PRIMARY KEY, shop_group INTEGER NOT NULL DEFAULT 0, ${shopCols});
    CREATE TABLE IF NOT EXISTS Skill_Magic_Main_us (
      dwID INTEGER PRIMARY KEY, szName TEXT NOT NULL DEFAULT '', iTarget INTEGER NOT NULL DEFAULT 0,
      iNeedLevel INTEGER NOT NULL DEFAULT 0, iExhaustMSP INTEGER NOT NULL DEFAULT 0,
      iExhaustHP INTEGER NOT NULL DEFAULT 0, consumed_item_id INTEGER NOT NULL DEFAULT 0,
      cast_time INTEGER NOT NULL DEFAULT 0, recast_time INTEGER NOT NULL DEFAULT 0,
      primary_skill_type INTEGER NOT NULL DEFAULT 0, secondary_skill_type INTEGER NOT NULL DEFAULT 0,
      valid_distance INTEGER NOT NULL DEFAULT 0, iFlyingFX INTEGER NOT NULL DEFAULT 0,
      required_item_id INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS Skill_Magic_2 (c000 INTEGER PRIMARY KEY, c005 INTEGER NOT NULL DEFAULT 1);
    CREATE TABLE IF NOT EXISTS Skill_Magic_3 (c000 INTEGER PRIMARY KEY, c002 INTEGER NOT NULL DEFAULT 0, c003 INTEGER NOT NULL DEFAULT 0);
    CREATE TABLE IF NOT EXISTS Skill_Magic_4 (c000 INTEGER PRIMARY KEY, c001 INTEGER NOT NULL DEFAULT 0, c003 INTEGER NOT NULL DEFAULT 0, c005 INTEGER NOT NULL DEFAULT 100);
    CREATE TABLE IF NOT EXISTS Skill_Magic_5 (c000 INTEGER PRIMARY KEY, c001 INTEGER NOT NULL DEFAULT 0);
    CREATE TABLE IF NOT EXISTS Skill_Magic_8 (c000 INTEGER PRIMARY KEY, c001 INTEGER NOT NULL DEFAULT 0);
    CREATE TABLE IF NOT EXISTS CharacterCreationSetting (SettingKey TEXT PRIMARY KEY, SettingValue TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS CharacterCreation (
      ChoiceKey INTEGER PRIMARY KEY, Nation INTEGER NOT NULL, Race INTEGER NOT NULL, RaceName TEXT NOT NULL,
      ClassID INTEGER NOT NULL, ClassName TEXT NOT NULL,
      MinStr INTEGER NOT NULL, MinHp INTEGER NOT NULL, MinDex INTEGER NOT NULL, MinInt INTEGER NOT NULL, MinMp INTEGER NOT NULL,
      BonusPoints INTEGER NOT NULL,
      FaceMin INTEGER NOT NULL, FaceMax INTEGER NOT NULL, FaceDefault INTEGER NOT NULL,
      HairStyleMin INTEGER NOT NULL, HairStyleMax INTEGER NOT NULL, HairStyleDefault INTEGER NOT NULL,
      HairColorMin INTEGER NOT NULL, HairColorMax INTEGER NOT NULL, HairColorDefault INTEGER NOT NULL,
      DefaultHair INTEGER NOT NULL
    );
    CREATE TABLE IF NOT EXISTS CharacterCreationErrorText (ErrorCode INTEGER PRIMARY KEY, TextID INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS NpcPosition (
      Id INTEGER PRIMARY KEY, NpcName TEXT NOT NULL, NpcZone INTEGER NOT NULL,
      XPosition REAL NOT NULL, YPosition REAL NOT NULL, ZPosition REAL NOT NULL,
      SSID INTEGER NOT NULL DEFAULT 0, NpcType INTEGER NOT NULL DEFAULT 0, NpcTag TEXT NOT NULL DEFAULT '',
      EventId INTEGER NOT NULL DEFAULT 0, ObjectId INTEGER NOT NULL DEFAULT 0, Nation INTEGER NOT NULL DEFAULT 0
    );
  `;
}

function ensureDefaultDataDb(dataDbPath) {
  if (fs.existsSync(dataDbPath)) return false;
  fs.mkdirSync(path.dirname(dataDbPath), { recursive: true });
  const db = new DatabaseSync(dataDbPath);
  try {
    db.exec('BEGIN;');
    db.exec(buildMinimalDataDbSchema());

    const ins = (sql, rows) => {
      const stmt = db.prepare(sql);
      for (const r of rows) stmt.run(...r);
    };

    ins('INSERT OR IGNORE INTO Nation (NationID, NationName) VALUES (?, ?)', [
      [1, 'Karus'], [2, 'El Morad'],
    ]);
    ins('INSERT OR IGNORE INTO ClassBase (BaseID, ClassName) VALUES (?, ?)', [
      [1, 'Warrior'], [2, 'Rogue'], [3, 'Magician'], [4, 'Priest'],
      [5, 'Warrior'], [6, 'Warrior'], [7, 'Rogue'], [8, 'Rogue'],
      [9, 'Magician'], [10, 'Magician'], [11, 'Priest'], [12, 'Priest'],
      [13, 'Porutu'], [14, 'Porutu'], [15, 'Porutu'],
    ]);
    ins('INSERT OR IGNORE INTO EquipmentSlot (SlotID, SlotName) VALUES (?, ?)', [
      [0, 'Sağ küpe'], [1, 'Kask'], [2, 'Sol küpe'], [3, 'Kolye'], [4, 'Zırh'], [5, 'Omuz'],
      [6, 'Sağ el'], [7, 'Kemer'], [8, 'Sol el'], [9, 'Sağ yüzük'], [10, 'Pantolon'],
      [11, 'Sol yüzük'], [12, 'Eldiven'], [13, 'Ayakkabı'],
    ]);
    ins('INSERT OR IGNORE INTO NpcPositionType (TypeId, TypeName) VALUES (?, ?)', [
      [0, 'Diğer'], [1, 'Misc / Rpr'], [2, 'Premium Misc'], [3, 'Banka'], [4, 'Potcu'], [5, 'Gate'],
    ]);
    ins('INSERT OR IGNORE INTO ZoneInfo (ZoneID, ZoneName) VALUES (?, ?)', [
      [10, 'Luferson Castle'], [20, 'El Morad Castle'], [110, 'Karus Eslant'], [120, 'El Morad Eslant'],
      [180, 'Old Karus'], [210, 'Moradon'], [280, 'Old El Morad'], [290, 'Old Moradon'],
      [300, 'Delos'], [310, 'Bifrost'], [320, 'Desperation Abyss'], [480, 'Arena'],
      [610, 'Napies Gorge'], [620, 'Alseids Prairie'], [630, 'Nieds Triangle'], [640, 'Nereids Island'],
      [710, 'Ronark Land'], [720, 'Ardream'], [730, 'Ronark Land Base'],
    ]);
    ins('INSERT OR IGNORE INTO Texts_us (dwID, szText) VALUES (?, ?)', [
      [6609, 'Connecting. Please wait.'],
    ]);
    ins('INSERT OR IGNORE INTO CharacterCreationSetting (SettingKey, SettingValue) VALUES (?, ?)', [
      ['format', 'native-character-creation-v1'],
      ['attributeOrder', '["STR","HP","DEX","INT","MP"]'],
      ['slotCount', '3'],
      ['nameMaxBytes', '20'],
    ]);
    // 1299 geçerli 14 (nation, race, classId) karakter oluşturma seçeneği
    ins(
      `INSERT OR IGNORE INTO CharacterCreation
       (ChoiceKey, Nation, Race, RaceName, ClassID, ClassName, MinStr, MinHp, MinDex, MinInt, MinMp, BonusPoints,
        FaceMin, FaceMax, FaceDefault, HairStyleMin, HairStyleMax, HairStyleDefault, HairColorMin, HairColorMax, HairColorDefault, DefaultHair)
       VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, 3, 0, 0, 2, 0, 0, 255, 0, 0)`,
      [
        [10101, 1, 1, 'Arch Tuarek', 101, 'Warrior', 65, 65, 60, 50, 50, 10],
        [20102, 1, 2, 'Tuarek', 102, 'Rogue', 60, 60, 70, 50, 50, 10],
        [20104, 1, 2, 'Tuarek', 104, 'Priest', 50, 60, 60, 70, 50, 10],
        [30103, 1, 3, 'Wrinkle Tuarek', 103, 'Magician', 50, 50, 70, 60, 60, 10],
        [40104, 1, 4, 'Puri Tuarek', 104, 'Priest', 50, 60, 60, 70, 50, 10],
        [110201, 2, 11, 'Barbarian', 201, 'Warrior', 65, 65, 60, 50, 50, 10],
        [120201, 2, 12, 'El Morad Male', 201, 'Warrior', 65, 65, 60, 50, 50, 10],
        [120202, 2, 12, 'El Morad Male', 202, 'Rogue', 60, 60, 70, 50, 50, 10],
        [120203, 2, 12, 'El Morad Male', 203, 'Magician', 50, 50, 70, 60, 60, 10],
        [120204, 2, 12, 'El Morad Male', 204, 'Priest', 50, 60, 60, 70, 50, 10],
        [130201, 2, 13, 'El Morad Female', 201, 'Warrior', 65, 65, 60, 50, 50, 10],
        [130202, 2, 13, 'El Morad Female', 202, 'Rogue', 60, 60, 70, 50, 50, 10],
        [130203, 2, 13, 'El Morad Female', 203, 'Magician', 50, 50, 70, 60, 60, 10],
        [130204, 2, 13, 'El Morad Female', 204, 'Priest', 50, 60, 60, 70, 50, 10],
      ],
    );
    db.exec('COMMIT;');
  } catch (err) {
    try { db.exec('ROLLBACK;'); } catch { /* yoksay */ }
    throw err;
  } finally {
    db.close();
  }
  return true;
}

function ensureRuntimeEnvironment({ rootDir, configPath, config }) {
  const created = [];

  if (configPath && ensureDefaultConfig(configPath)) {
    created.push(configPath);
  }

  const dbFile = path.resolve(rootDir, config?.database?.filename || 'data/ko_manager.sqlite');
  const managersDir = path.resolve(rootDir, config?.managers?.dataDir || 'managers');
  const dataDbPath = path.resolve(rootDir, config?.managers?.dataDb || '../Data.db');
  const dataRoot = path.dirname(dataDbPath);

  const dirs = [
    path.dirname(dbFile),
    path.join(path.dirname(dbFile), 'warp'),
    managersDir,
    path.join(managersDir, 'builds'),
    path.join(managersDir, 'instances'),
    path.join(rootDir, 'clanmarks'),
    path.join(dataRoot, 'NavigationBlocks'),
    path.join(dataRoot, 'data_1298'),
  ];
  for (const d of dirs) {
    if (!fs.existsSync(d)) {
      fs.mkdirSync(d, { recursive: true });
      created.push(d);
    }
  }

  const npc1298Path = path.join(dataRoot, 'data_1298', 'npc_positions.json');
  if (!fs.existsSync(npc1298Path)) {
    fs.writeFileSync(npc1298Path, '[]\n', 'utf8');
    created.push(npc1298Path);
  }

  if (ensureDefaultDataDb(dataDbPath)) {
    created.push(dataDbPath);
  }

  return { created, dbFile, dataDbPath, managersDir };
}

module.exports = { ensureDefaultConfig, ensureDefaultDataDb, ensureRuntimeEnvironment };
