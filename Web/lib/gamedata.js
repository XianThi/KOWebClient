'use strict';

// Data.db (SQLite): Manager ile ortak sabit oyun verisi. Açılışta (ve admin isteğiyle) bir kez salt okunur
// okunur, dosya hemen kapatılır; istekler yalnızca bellekteki kopyadan cevaplanır.
// Eşya ve metin tabloları (Item_Org_us, Item_Ext_<n>_us, Texts_us ...) web'de kullanılmadığı için yüklenmez; eşya araması Manager'dadır.
// Texts_us'tan yalnızca panelin gösterdiği birkaç metin (UI_TEXTS) okunur.
// Tablo/kolon eşleştirmesi: SQLite/DataPak_Eslestirme.md

// node:sqlite yüklenirken basılan "experimental" uyarısı her açılışta gürültü yapmasın
const emitWarning = process.emitWarning;
process.emitWarning = (warning, ...rest) => (String(warning).includes('SQLite') ? undefined : emitWarning.call(process, warning, ...rest));
const fs = require('node:fs');
const path = require('node:path');
const { DatabaseSync } = require('node:sqlite');
process.emitWarning = emitWarning;

function names(db, sql) {
  const map = {};
  for (const row of db.prepare(sql).all()) map[row.id] = row.name;
  return map;
}

// Panelde istemci metniyle gösterilenler: 6609 "Connecting. Please wait." (sunucuya bağlanırken)
const UI_TEXTS = [6609];

function readTexts(db) {
  const texts = {};
  const query = db.prepare('SELECT szText FROM Texts_us WHERE dwID = ?');
  for (const id of UI_TEXTS) texts[id] = query.get(id)?.szText || '';
  return texts;
}

function readCreation(db) {
  const settings = {};
  for (const r of db.prepare('SELECT SettingKey AS k, SettingValue AS v FROM CharacterCreationSetting').all()) settings[r.k] = r.v;
  const choices = db.prepare('SELECT * FROM CharacterCreation ORDER BY ChoiceKey').all().map((r) => ({
    key: r.ChoiceKey,
    nation: r.Nation,
    race: r.Race,
    raceName: r.RaceName,
    classId: r.ClassID,
    className: r.ClassName,
    minimumAttributes: [r.MinStr, r.MinHp, r.MinDex, r.MinInt, r.MinMp],
    bonusPoints: r.BonusPoints,
    face: { min: r.FaceMin, max: r.FaceMax, default: r.FaceDefault },
    hairStyle: { min: r.HairStyleMin, max: r.HairStyleMax, default: r.HairStyleDefault },
    hairColor: { min: r.HairColorMin, max: r.HairColorMax, default: r.HairColorDefault },
    defaultHair: r.DefaultHair,
  }));
  return {
    attributeOrder: settings.attributeOrder ? JSON.parse(settings.attributeOrder) : [],
    slotCount: Number(settings.slotCount) || 4,
    nameMaxBytes: Number(settings.nameMaxBytes) || 20,
    choices,
  };
}

// NpcPosition (hizmet NPC'leri ve gate'ler; NpcZone oyundaki bölge), NpcPositionType ve WarpInfo. Tablo yoksa boş.
function readPositions(db) {
  const has = (table) => !!db.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?").get(table);
  const npcPositions = has('NpcPosition')
    ? db.prepare('SELECT * FROM NpcPosition ORDER BY Id').all().map((r) => ({
      id: r.Id, name: r.NpcName, zone: r.NpcZone, x: r.XPosition, y: r.YPosition, z: r.ZPosition, ssid: r.SSID,
      type: r.NpcType, tag: r.NpcTag, eventId: r.EventId || 0, objectId: r.ObjectId || 0, nation: r.Nation || 0,
    }))
    : [];
  const npcTypes = has('NpcPositionType') ? names(db, 'SELECT TypeId AS id, TypeName AS name FROM NpcPositionType') : {};
  // Ürün listesi olan dükkan grupları (NPC kaydındaki sellingGroup x 1000)
  const shopGroups = has('itemsell_table') ? db.prepare('SELECT DISTINCT shop_group AS g FROM itemsell_table').all().map((r) => r.g) : [];
  return { npcPositions, npcTypes, shopGroups };
}

class GameData {
  constructor(file) {
    this.file = file;
    this.data = null;
    this.error = null;
    this.loadedAt = null;
    this._npc1298Path = path.join(path.dirname(file), 'data_1298', 'npc_positions.json');
    this._npc1298Mtime = -1;
    this._npc1298Cache = [];
  }

  npcPositions1298() {
    try {
      const st = fs.statSync(this._npc1298Path);
      if (st.mtimeMs !== this._npc1298Mtime) {
        const parsed = JSON.parse(fs.readFileSync(this._npc1298Path, 'utf8'));
        this._npc1298Cache = Array.isArray(parsed) ? parsed : [];
        this._npc1298Mtime = st.mtimeMs;
      }
    } catch {
      this._npc1298Cache = [];
      this._npc1298Mtime = -1;
    }
    return this._npc1298Cache;
  }

  // Hata olursa önceki veri korunur; hata metni view() ile görünür.
  load() {
    let db;
    try {
      db = new DatabaseSync(this.file, { readOnly: true });
      this.data = {
        nations: names(db, 'SELECT NationID AS id, NationName AS name FROM Nation'),
        classes: names(db, 'SELECT BaseID AS id, ClassName AS name FROM ClassBase'),
        equipmentSlots: names(db, 'SELECT SlotID AS id, SlotName AS name FROM EquipmentSlot'),
        zones: names(db, 'SELECT ZoneID AS id, ZoneName AS name FROM ZoneInfo'),
        races: names(db, 'SELECT DISTINCT Race AS id, RaceName AS name FROM CharacterCreation'),
        creation: readCreation(db),
        texts: readTexts(db),
        ...readPositions(db),
      };
      this.error = null;
      this.loadedAt = Date.now();
      const d = this.data;
      console.log(`[data] Oyun verisi yüklendi: ${this.file} (${Object.keys(d.zones).length} bölge, ${d.creation.choices.length} karakter seçeneği)`);
    } catch (err) {
      this.error = err.message;
      console.warn(`[data] Oyun verisi yüklenemedi (${this.file}): ${err.message}`);
    } finally {
      db?.close();
    }
    return this.view();
  }

  get loaded() {
    return this.data !== null;
  }

  nationName(id) {
    return this.data?.nations[id] || '';
  }

  zoneName(id) {
    return this.data?.zones[id] || '';
  }

  view() {
    return {
      loaded: this.loaded,
      file: this.file,
      loadedAt: this.loadedAt,
      error: this.error,
      ...(this.data || {}),
      npcPositions1298: this.npcPositions1298(),
    };
  }
}

module.exports = { GameData };
