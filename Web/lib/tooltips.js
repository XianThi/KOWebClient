'use strict';

// Item / Skill ikonları ve tooltipleri — saf web yapısı.
// Veri Data.db'den (Item_Org_us, Item_Ext_<n>_us, Skill_Magic_Main_us, Texts_us) okunur, satır metinleri Texts_us
// şablonlarıyla kurulur ve tarayıcıya düz JSON (metin + renk satırları, PNG yolu) gönderilir; tarayıcı yalnızca
// div/CSS/PNG ile çizer. İkonlar public/icons altındaki hazır PNG'lerdir (T_itemicon_*, T_skillicon_*).
// Veri ilk istekte yüklenir, IDLE_MS boyunca kullanılmazsa bellekten atılır (panel çoğu zaman tooltipsiz çalışır).

const fs = require('fs');
const path = require('path');
require('./gamedata'); // node:sqlite "experimental" uyarısını bastırarak yükler
const { DatabaseSync } = require('node:sqlite');
const COLUMNS = require('./item-columns.json');

const IDLE_MS = 10 * 60 * 1000;
const CACHE_LIMIT = 5000;

// Tooltip başlığı (Texts_us): equipment / inventory; banka (warehouse) başlıksızdır
const CONTEXT_TITLE = { equipment: 0xa446, inventory: 0xa444 };
// Nadirlik: ad rengi ve Texts_us etiketi
const RARITY_COLOR = { 0: '#ffffff', 1: '#87ceeb', 2: '#ffff00', 3: '#7fff00', 4: '#dcc77c', 5: '#c87cc7', 6: '#00bfff', 7: '#c87cc7', 8: '#00ffcc', 9: '#00ffcc', 11: '#ff83a6', 12: '#ffad4d' };
const RARITY_TEXT = { 0: 0x962, 1: 0x964, 2: 0x963, 3: 0x961, 4: 0x965, 5: 0x966, 6: 0x967, 8: 0x96a, 11: 0x969, 12: 0x968 };
// byClass -> tür etiketi (Texts_us)
const TYPE_TEXT = { 11: 0x9d2, 12: 0x9d2, 21: 0x9e1, 22: 0x9e2, 31: 0x9cb, 32: 0x9cc, 41: 0x9d8, 42: 0x9d9, 43: 0x9d8, 51: 0x9df, 52: 0x9da, 60: 0x9de, 61: 0x9da, 62: 0x9da, 63: 0x9da, 70: 0x9ce, 71: 0x9cf, 80: 0x9d0, 91: 0x9d3, 92: 0x9c5, 93: 0x9dc, 94: 0x9cd, 95: 0x9d1, 96: 0x9d6, 97: 0x9db, 98: 0x9dd, 99: 0x9e5, 100: 0x9d7, 101: 0x9e9, 110: 0x9e0, 120: 0x9ca, 130: 0x9d5, 140: 0x9eb, 150: 0x9e6, 151: 0x9e7, 181: 0x9ea, 200: 0x9ec, 210: 0x9c9, 220: 0x9c8, 230: 0x9c6, 240: 0x9c7, 252: 0x9e8 };
// Satır renkleri (oyun istemcisinin varsayılan tooltip renkleri)
const COLOR = {
  normal: '#ffffff', stat: '#adff2f', missing: '#f15f5f', defense: '#5cd1e5', element: '#86e57f', remark: '#ffffff',
  setTitle: '#cdc300', setWorn: '#eaf50c', setMissing: '#808080', cospre: '#adff2f', skill: '#1e90ff',
};
// Uzantı bonusları: kolon, Texts_us şablonu, renk
const BONUSES = [
  ['siBonusStr', 0x11a9, 'stat'], ['siBonusSta', 0x12c2, 'stat'], ['siBonusDex', 0x11a6, 'stat'], ['siBonusInt', 0x11a8, 'stat'],
  ['siBonusMagicAttak', 0x11a5, 'stat'], ['siBonusHP', 0x11a7, 'stat'], ['siBonusMSP', 0x11aa, 'stat'],
  ['byDamageFire', 0x119c, 'element'], ['byDamageIce', 0x119d, 'element'], ['byDamageThuner', 0x119e, 'element'], ['byDamagePoison', 0x119f, 'element'],
  ['byStillHP', 0x11a0, 'element'], ['byStillMP', 0x11a2, 'element'], ['byDamageMP', 0x11a1, 'element'], ['byReturnPhysicalDamage', 0x11cb, 'element'],
  ['siDefenseRateDagger', 0x11b2, 'defense'], ['siDefenseRateSword', 0x1204, 'defense'], ['siDefenseRateBlow', 0x11b4, 'defense'], ['siDefenseRateAxe', 0x11b1, 'defense'],
  ['siDefenseRateSpear', 0x11b0, 'defense'], ['siDefenseRateArrow', 0x11b3, 'defense'], ['additional_weapon_defense', 0x11af, 'defense'],
  ['siRegistFire', 0x11c4, 'defense'], ['siRegistIce', 0x11c5, 'defense'], ['siRegistElec', 0x11c3, 'defense'], ['siRegistMagic', 0x11c6, 'defense'],
  ['siRegistPoison', 0x11c7, 'defense'], ['siRegistCurse', 0x11c2, 'defense'],
];
// Gereksinimler: Item_Org kolonu, Item_Ext ek değeri, Texts_us şablonu, temel değer sıfırsa gösterilmez mi
const REQUIREMENTS = [
  ['cNeedLevel', 'siNeedLevel', 0x11bd, false],
  ['byNeedStrength', 'siNeedStrength', 0x11c0, true], ['byNeedStamina', 'siNeedStamina', 0x11bf, true], ['byNeedDexterity', 'siNeedDexterity', 0x11ba, true],
  ['byNeedInteli', 'siNeedInteli', 0x11bc, false], ['byNeedMagicAttack', 'siNeedMagicAttack', 0x11b9, false],
];
// Set_Item (set_item_us): c000 kayıt kimliği, c001 ad, c002..c026 signed SHORT alanlar (istemci kaydında +0x1C..+0x4C,
// 2 bayt adımlı: kolon = c(2 + (ofset - 0x1C) / 2)), c027..c039 BYTE ek alanlar (tooltipte okunmaz).
// Aynı tablo üç ayrı yoldan okunur; her yolun alan sırası ve metni ayrıdır (istemci 00C78620 / 00C77C90 / 00C79350).
const SET_FIRST = 0x1c;
const SET_SHORTS = 25;
// Takılı set (grup 101..199): ofset, Texts_us, renk, dönüşüm
const SET_BONUSES = [
  [0x1e, 0x11a7, 'stat'], [0x20, 0x11aa, 'stat'], [0x22, 0x11a9, 'stat'], [0x24, 0x12c2, 'stat'], [0x26, 0x11a6, 'stat'], [0x28, 0x11a8, 'stat'],
  [0x2a, 0x11a5, 'stat'], [0x46, 0x1202, 'stat', 'weight'], [0x48, 0x1203, 'stat'], [0x1c, 0x11ae, 'stat'],
  [0x2c, 0x11c4, 'defense'], [0x2e, 0x11c5, 'defense'], [0x30, 0x11c3, 'defense'], [0x34, 0x11c6, 'defense'], [0x32, 0x11c7, 'defense'], [0x36, 0x11c2, 'defense'],
  [0x44, 0x2590, 'defense', null, 0x42, 5],
];
// PVP/PVE (grup >= 200): ofset, Texts_us, renk, dönüşüm, seçici ofseti, seçici değeri
const PVP_BONUSES = [[0x40, 0x11ef, 'cospre', null, 0x3e, 0], [0x40, 0x258f, 'cospre', null, 0x3e, 5], [0x44, 0x2590, 'defense', null, 0x42, 5]];
// Cospre / tekil eşya (kostüm): anahtar tam eşya ID'si
const COSPRE_BONUSES = [
  [0x3a, 0x2580], [0x38, 0x2581], [0x1e, 0x2582], [0x1c, 0x2583], [0x3c, 0x2584],
  [0x22, 0x11a9], [0x24, 0x12c2], [0x26, 0x11a6], [0x28, 0x11a8], [0x2a, 0x11aa],
  [0x40, 0x2585, null, 0x3e, 1], [0x40, 0x2586, null, 0x3e, 2], [0x40, 0x2587, null, 0x3e, 3], [0x40, 0x2588, null, 0x3e, 4], [0x40, 0x258f, null, 0x3e, 5],
  [0x44, 0x2589, null, 0x42, 1], [0x44, 0x258a, null, 0x42, 2], [0x44, 0x258b, null, 0x42, 3], [0x44, 0x258c, null, 0x42, 4], [0x44, 0x258e, null, 0x42, 0],
  [0x46, 0x1202, 'weight'], [0x48, 0x1203], [0x4a, 0xafca], [0x4c, 0xafd2],
].map(([offset, tid, transform, selector, selectorValue]) => [offset, tid, 'cospre', transform, selector, selectorValue]);
const EQUIPMENT_SLOTS = 14;
// Skill hedef türü (required_item_id kolonu) -> Texts_us
const SKILL_TARGET = { 0: 0x10cf, 1: 0x10d8, 2: 0x10d9, 3: 0x10da, 4: 0x10db, 5: 0x10dc, 6: 0x10dd, 7: 0x10de, 8: 0x10df, 10: 0x10d0, 11: 0x10d1, 12: 0x10d2, 13: 0x10d3, 21: 0x10d4, 22: 0x10d5, 23: 0x10d6, 24: 0x10d7 };

const ORG_FIELDS = ['dwID', 'byExtIndex', 'szName', 'szRemark', 'dwIDIcon', 'byClass', 'byAttachPoint', 'byNeedRace', 'byNeedClass', 'siDamage', 'siAttackInterval',
  'siAttackRange', 'siWeight', 'siMaxDurability', 'siDefense', 'byContable', 'cNeedLevel', 'byNeedStrength', 'byNeedStamina', 'byNeedDexterity', 'byNeedInteli',
  'byNeedMagicAttack', 'byGrade', 'iPrice', 'iSaleType'];
const EXT_FIELDS = ['dwID', 'szHeader', 'dwBaseID', 'dwIDIcon', 'byMagicOrRare', 'siPriceMultiply', 'siDamage', 'siAttackIntervalPercentage', 'siHitRate', 'siEvationRate', 'siMaxDurability',
  'siDefense', 'bySoulBind', 'dwEffectID1', ...BONUSES.map((b) => b[0]), ...REQUIREMENTS.map((r) => r[1])];
const SKILL_FIELDS = ['dwID', 'szName', 'szDesc', 'iNeedLevel', 'iExhaustMSP', 'required_item_id', 'consumed_item_id', 'icon_resource_id',
  'iTarget', 'cast_time', 'recast_time', 'primary_skill_type', 'valid_distance'];

// Tablodan yalnızca istenen kolonları (Data.db kolon sırasına göre) nesne olarak okur
// İfade skill'lerinin tükettiği eşya (Item_Org_us: Emoticon Item); 4. tür ama buff değil
const EMOTICON_ITEM = 811071000;

function readTable(db, table, columns, fields) {
  const idx = fields.map((f) => {
    const i = columns.indexOf(f);
    if (i < 0) throw new Error(`${table}: ${f} kolonu tanımlı değil`);
    return i;
  });
  const stmt = db.prepare(`SELECT * FROM "${table}"`);
  stmt.setReturnArrays(true);
  return stmt.all().map((row) => {
    if (row.length !== columns.length) throw new Error(`${table}: ${row.length} kolon, beklenen ${columns.length}`);
    const o = {};
    fields.forEach((f, k) => { o[f] = row[idx[k]]; });
    return o;
  });
}

// "%d", "%s", "%.2f", "%%" yer tutucuları
function format(template, ...values) {
  let i = 0;
  return String(template ?? '').replace(/%%|%[\d.]*[dfs]/g, (m) => {
    if (m === '%%') return '%';
    const v = values[i++];
    if (m.endsWith('f')) return Number(v).toFixed(Number(m.match(/\.(\d+)/)?.[1] ?? 0));
    return String(v ?? '');
  });
}

const pad = (n, width) => String(n).padStart(width, '0');
const noah = (n) => Number(n).toLocaleString('tr-TR');

// NPC satış ve tamir (RPR) fiyatı — istemci formülü (önceki web projesi item-prices.js): satış 32 bit tamsayı çarpımı,
// tamir float32: (eksik/azami) * (p^0.82 + (p-10)/10000), premiumda yarı indirim. Yalnızca gösterim içindir.
const f32 = Math.fround;
const s16 = (n) => (Number(n) << 16) >> 16;
function prices(b, e, maxDurability, durability, premium) {
  const product = Math.imul(b.iPrice | 0, s16(e.siPriceMultiply));
  const sale = b.iSaleType === 1 ? product : Math.max(0, Math.trunc(product / (premium ? 4 : 6)));
  const repairable = maxDurability > 0 && maxDurability !== 1 && ![1, 3].includes(b.byContable) && b.byClass !== 255 && b.iSaleType !== 2;
  if (!repairable || durability === null) return { sale, repair: null, repairable };
  const p = f32(f32(b.iPrice | 0) * f32(s16(e.siPriceMultiply)));
  const whole = f32(f32(Math.pow(p, 0.8199999928474426)) + f32(f32(p - 10) / 10000));
  let cost = f32(f32(f32(maxDurability - Math.max(0, Math.min(maxDurability, durability))) / f32(maxDurability)) * whole);
  if (premium) cost = f32(cost - f32(Math.trunc(cost * 0.5)));
  return { sale, repair: Number.isFinite(cost) ? Math.max(0, Math.trunc(cost)) : null, repairable };
}

// Ticaret kısıtlaması (önceki web projesi item-restrictions.js): eşya ID'si ve byNeedRace; bağlı/mühürlü durum trade edilmez
const RESTRICTION_TEXT = {
  4580: 'Trade edilmez, NPC’ye satılamaz, bankaya konulamaz.', 4581: 'Trade edilmez, NPC’ye satılamaz.',
  4595: 'Trade edilmez, NPC’ye satılamaz, silinemez.', 4596: 'Trade edilmez, silinemez.', 4597: '72 saat sonra trade edilebilir.',
  4600: 'Trade edilmez, NPC’ye satılamaz, silinemez.', 45020: 'Trade edilmez, NPC’ye satılamaz, silinemez, bankaya konulamaz.',
};
function restriction(id, needRace, status) {
  const local = id % 1000000000;
  const textId = local >= 900000000 ? ([50, 69, 70].includes(needRace) ? 45020 : 4580)
    : ({ 20: 4581, 50: 4595, 69: 4597, 70: 4596, 71: 4596, 73: 4580, 74: 4600, 76: 4595, 77: 4580 })[needRace] ?? null;
  const bound = [4, 8, 12].includes(status) || (needRace === 74 && status === 16);
  const lines = [];
  if (textId) lines.push(RESTRICTION_TEXT[textId]);
  if (bound && (!textId || textId === 4597)) lines.push('Trade edilmez.');
  return lines;
}

// Eşya anlık durumu (flag) ve süre sonu (önceki web projesi item-details.js)
function duration(seconds) {
  seconds = Math.max(0, Math.floor(seconds));
  const d = Math.floor(seconds / 86400), h = Math.floor(seconds / 3600) % 24, m = Math.floor(seconds / 60) % 60;
  return [d ? `${d} gün` : '', h ? `${h} saat` : '', m ? `${m} dakika` : ''].filter(Boolean).join(' ') || '1 dakikadan az';
}
function instanceLines(needRace, status, expiration) {
  const lines = [];
  if ([1, 2].includes(status)) lines.push('Kiralık eşya.');
  if (status === 7) lines.push('Kuşanınca karaktere bağlanır.');
  if (status === 8) lines.push('Karaktere bağlı eşya · Trade edilmez.');
  if ([4, 12].includes(status)) lines.push('Mühürlü eşya · Trade edilmez.');
  if (needRace === 74) lines.push(status === 16 ? 'Tek seferlik trade hakkı kullanılmış.' : 'Yalnız bir kez trade edilebilir.');
  if (status && ![1, 2, 4, 7, 8, 12, 16].includes(status)) lines.push(`Eşya durumu: ${status}.`);
  if (expiration > 0) {
    const date = new Intl.DateTimeFormat('tr-TR', { timeZone: 'Europe/Istanbul', dateStyle: 'short', timeStyle: 'short' }).format(new Date(expiration * 1000));
    const left = expiration - Date.now() / 1000;
    lines.push(`Süre sonu: ${date}`);
    lines.push(left <= 0 ? 'Süresi doldu.' : `Kalan süre: ${duration(left)}`);
  }
  return lines;
}

class Tooltips {
  constructor({ gameData, iconsDir }) {
    this.gameData = gameData;
    this.iconsDir = iconsDir;
    this.data = null;
    this.data1298 = null;
    this.error = null;
    this.cache = new Map();
    this.idleTimer = null;
  }

  // Data.db değişince çağrılır: veri atılır, sonraki istekte yeniden yüklenir
  reset() {
    this.data = null;
    this.data1298 = null;
    this.error = null;
    this.cache.clear();
  }

  ensure() {
    clearTimeout(this.idleTimer);
    this.idleTimer = setTimeout(() => this.reset(), IDLE_MS);
    this.idleTimer.unref?.();
    if (this.data) return true;
    let db;
    try {
      const started = Date.now();
      db = new DatabaseSync(this.gameData.file, { readOnly: true });
      const names = new Map(db.prepare("SELECT name FROM sqlite_master WHERE type = 'table'").all().map((r) => [r.name.toLowerCase(), r.name]));
      const basics = new Map(readTable(db, 'Item_Org_us', COLUMNS.itemOrg, ORG_FIELDS).map((b) => [b.dwID, b]));
      const exts = new Map(); // ExtIndex -> Map(ExtID -> satır)
      for (const [lower, name] of names) {
        const m = /^item_ext_(\d+)_us$/.exec(lower);
        if (m) exts.set(Number(m[1]), new Map(readTable(db, name, COLUMNS.itemExt, EXT_FIELDS).map((e) => [e.dwID, e])));
      }
      const skills = new Map(readTable(db, 'Skill_Magic_Main_us', COLUMNS.skillMain, SKILL_FIELDS).map((s) => [s.dwID, s]));
      const t4Table = names.get('skill_magic_4');
      if (t4Table) {
        const st4 = db.prepare(`SELECT c000, c001 FROM "${t4Table}"`);
        st4.setReturnArrays(true);
        for (const [id, bt] of st4.all()) { const sk = skills.get(Number(id)); if (sk) sk.buffType = Number(bt) || 0; }
      }
      const t3Table = names.get('skill_magic_3');
      if (t3Table) {
        const st3 = db.prepare(`SELECT c000, c003, c004 FROM "${t3Table}"`);
        st3.setReturnArrays(true);
        for (const [id, sd, dd] of st3.all()) { const sk = skills.get(Number(id)); if (sk) { sk.healAmount = Number(sd) || 0; sk.hotAmount = Number(dd) || 0; } }
      }
      const stmt = db.prepare('SELECT dwID, szText FROM Texts_us');
      stmt.setReturnArrays(true);
      const texts = new Map(stmt.all());
      // Set_Item: kimlik -> { name, values (25 signed SHORT) }; tablo yoksa set/cospre satırları çıkmaz
      const setItems = new Map();
      const setTable = names.get('set_item_us');
      if (setTable) {
        const cols = ['c000', 'c001', ...Array.from({ length: SET_SHORTS }, (_, i) => `c${pad(i + 2, 3)}`)];
        const setStmt = db.prepare(`SELECT ${cols.join(', ')} FROM "${setTable}"`);
        setStmt.setReturnArrays(true);
        for (const [key, name, ...values] of setStmt.all()) setItems.set(Number(key), { name: String(name ?? ''), values: values.map(s16) });
      }
      // Set üyeleri (grup 101..199): Basic artan ID sırası, takılma noktası % 100 başına ilk kayıt
      const setMembers = new Map();
      for (const b of [...basics.values()].sort((x, y) => x.dwID - y.dwID)) {
        if (b.byNeedRace <= 100 || b.byNeedRace >= 200) continue;
        if (!setMembers.has(b.byNeedRace)) setMembers.set(b.byNeedRace, new Map());
        const roles = setMembers.get(b.byNeedRace);
        const role = b.byAttachPoint % 100;
        if (!roles.has(role)) roles.set(role, b.szName);
      }
      const icons = new Set();
      for (const sub of ['item', 'skill']) {
        const dir = path.join(this.iconsDir, sub);
        if (fs.existsSync(dir)) for (const f of fs.readdirSync(dir)) icons.add(`${sub}/${f}`.toLowerCase());
      }
      this.data = { basics, exts, skills, texts, setItems, setMembers, icons, files: new Map() };
      this.data1298 = this.load1298(this.data);
      this.error = null;
      console.log(`[tooltip] Veri yüklendi: ${basics.size} eşya, ${exts.size} uzantı grubu, ${skills.size} skill, ${setItems.size} set kaydı (${Date.now() - started} ms)`);
      return true;
    } catch (err) {
      this.error = err.message;
      console.warn(`[tooltip] Veri yüklenemedi: ${err.message}`);
      return false;
    } finally {
      db?.close();
    }
  }

  load1298(base) {
    const dir = path.join(path.dirname(this.gameData.file), 'data_1298');
    if (!fs.existsSync(dir)) return null;
    const readJson = (name) => {
      const file = path.join(dir, name);
      return fs.existsSync(file) ? JSON.parse(fs.readFileSync(file, 'utf8')) : null;
    };
    try {
      const started = Date.now();
      const basics = new Map(base.basics);
      const itemsJson = readJson('items.json');
      let itemsCount = 0;
      if (itemsJson && typeof itemsJson === 'object') {
        for (const [k, v] of Object.entries(itemsJson)) {
          const id = Number(k);
          if (!Number.isSafeInteger(id) || !v || typeof v !== 'object') continue;
          const prev = basics.get(id);
          basics.set(id, {
            dwID: id,
            byExtIndex: Number(v.ext) || 0,
            szName: String(v.name ?? ''),
            szRemark: String(v.remark ?? ''),
            dwIDIcon: Number(v.icon) || prev?.dwIDIcon || 0,
            byClass: Number(v.class) || 0,
            byAttachPoint: Number(v.attach) || 0,
            byNeedRace: Number(v.need_race) || 0,
            byNeedClass: Number(v.need_class) || 0,
            siDamage: Number(v.damage) || 0,
            siAttackInterval: Number(v.interval) || 0,
            siAttackRange: Number(v.range) || 0,
            siWeight: Number(v.weight) || 0,
            siMaxDurability: Number(v.durability) || 0,
            siDefense: Number(v.defense) || 0,
            byContable: Number(v.contable) || 0,
            cNeedLevel: prev?.cNeedLevel ?? 0,
            byNeedStrength: Number(v.need_str) || 0,
            byNeedStamina: Number(v.need_sta) || 0,
            byNeedDexterity: Number(v.need_dex) || 0,
            byNeedInteli: Number(v.need_intel) || 0,
            byNeedMagicAttack: Number(v.need_cha) || 0,
            byGrade: Number(v.grade) || 0,
            iPrice: Number(v.price) || 0,
            iSaleType: Number(v.sale_type) || 0,
          });
          itemsCount++;
        }
      }
      const mapExt = (dwID, v) => ({
        dwID,
        szHeader: String(v.header ?? ''),
        dwBaseID: 0,
        dwIDIcon: Number(v.icon) || 0,
        byMagicOrRare: Number(v.magic_or_rare) || 0,
        siPriceMultiply: Number(v.price_multiply) || 0,
        siDamage: Number(v.damage) || 0,
        siAttackIntervalPercentage: Number(v.interval_pct) || 100,
        siHitRate: Number(v.hit_rate) || 0,
        siEvationRate: Number(v.evasion_rate) || 0,
        siMaxDurability: Number(v.durability) || 0,
        siDefense: Number(v.defense) || 0,
        bySoulBind: Number(v.soul_bind) || 0,
        dwEffectID1: 0,
        siBonusStr: Number(v.bonus_str) || 0,
        siBonusSta: Number(v.bonus_sta) || 0,
        siBonusDex: Number(v.bonus_dex) || 0,
        siBonusInt: Number(v.bonus_intel) || 0,
        siBonusMagicAttak: Number(v.bonus_cha) || 0,
        siBonusHP: Number(v.bonus_hp) || 0,
        siBonusMSP: Number(v.bonus_mp) || 0,
        byDamageFire: Number(v.dmg_fire) || 0,
        byDamageIce: Number(v.dmg_ice) || 0,
        byDamageThuner: Number(v.dmg_thunder) || 0,
        byDamagePoison: Number(v.dmg_poison) || 0,
        byStillHP: Number(v.steal_hp) || 0,
        byStillMP: Number(v.steal_mp) || 0,
        byDamageMP: Number(v.dmg_mp) || 0,
        byReturnPhysicalDamage: Number(v.reflect_damage) || 0,
        siDefenseRateDagger: Number(v.def_dagger) || 0,
        siDefenseRateSword: Number(v.def_sword) || 0,
        siDefenseRateBlow: Number(v.def_blow) || 0,
        siDefenseRateAxe: Number(v.def_axe) || 0,
        siDefenseRateSpear: Number(v.def_spear) || 0,
        siDefenseRateArrow: Number(v.def_arrow) || 0,
        additional_weapon_defense: 0,
        siRegistFire: Number(v.resist_fire) || 0,
        siRegistIce: Number(v.resist_ice) || 0,
        siRegistElec: Number(v.resist_elec) || 0,
        siRegistMagic: Number(v.resist_magic) || 0,
        siRegistPoison: Number(v.resist_poison) || 0,
        siRegistCurse: Number(v.resist_curse) || 0,
        siNeedLevel: 0,
        siNeedStrength: Number(v.need_str) || 0,
        siNeedStamina: Number(v.need_sta) || 0,
        siNeedDexterity: Number(v.need_dex) || 0,
        siNeedInteli: Number(v.need_intel) || 0,
        siNeedMagicAttack: Number(v.need_cha) || 0,
      });
      const exts = new Map(base.exts);
      const extJson = readJson('item_ext.json');
      const byGroup = new Map();
      let extCount = 0;
      if (extJson && typeof extJson === 'object') {
        for (const [k, v] of Object.entries(extJson)) {
          const [gStr, eStr] = k.split(':');
          const g = Number(gStr);
          const eId = Number(eStr);
          if (!Number.isSafeInteger(g) || !Number.isSafeInteger(eId) || !v || typeof v !== 'object') continue;
          if (!byGroup.has(g)) byGroup.set(g, new Map());
          byGroup.get(g).set(eId, mapExt(eId, v));
          extCount++;
        }
        for (const [g, m] of byGroup) exts.set(g, m);
      }
      const extExact = new Map();
      const exactJson = readJson('item_ext_exact.json');
      if (exactJson && typeof exactJson === 'object') {
        for (const [k, v] of Object.entries(exactJson)) {
          const id = Number(k);
          if (!Number.isSafeInteger(id) || !v || typeof v !== 'object') continue;
          extExact.set(id, mapExt(id % 1000, v));
        }
      }
      const skills = new Map(base.skills);
      const skillsJson = readJson('skills.json');
      let skillsCount = 0;
      if (skillsJson?.main && typeof skillsJson.main === 'object') {
        for (const [k, v] of Object.entries(skillsJson.main)) {
          const id = Number(k);
          if (!Number.isSafeInteger(id) || !v || typeof v !== 'object') continue;
          const prev = skills.get(id);
          skills.set(id, {
            dwID: id,
            szName: String(v.name ?? ''),
            szDesc: String(v.desc ?? ''),
            iNeedLevel: Number(v.need_level) || 0,
            iExhaustMSP: Number(v.mp) || 0,
            required_item_id: Number(v.need_item) || 0,
            consumed_item_id: Number(v.exhaust_item) || 0,
            icon_resource_id: prev?.icon_resource_id ?? 0,
            iTarget: Number(v.target) || 0,
            cast_time: Number(v.cast_time) || 0,
            recast_time: Number(v.cooldown) || 0,
            primary_skill_type: Number(v.type1) || 0,
            valid_distance: Number(v.range) || 0,
            buffType: Number(skillsJson.t4?.[k]?.buff_type) || 0,
            healAmount: Number(skillsJson.t3?.[k]?.start_damage) || 0,
            hotAmount: Number(skillsJson.t3?.[k]?.dura_damage) || 0,
          });
          skillsCount++;
        }
      }
      const texts = new Map(base.texts);
      const textsJson = readJson('texts.json');
      if (textsJson && typeof textsJson === 'object') {
        for (const [k, v] of Object.entries(textsJson)) {
          const id = Number(k);
          if (Number.isSafeInteger(id) && typeof v === 'string') texts.set(id, v);
        }
      }
      console.log(`[tooltip] 1298 verisi yüklendi: ${itemsCount} eşya, ${extCount} uzantı, ${extExact.size} tam-ID uzantı, ${skillsCount} skill (${Date.now() - started} ms)`);
      return { basics, exts, extExact, skills, texts, setItems: base.setItems, setMembers: base.setMembers, icons: base.icons, files: new Map() };
    } catch (err) {
      console.warn(`[tooltip] 1298 verisi yüklenemedi: ${err.message}`);
      return null;
    }
  }

  dataset(profile) {
    return profile === 'ko_1298' && this.data1298 ? this.data1298 : this.data;
  }

  text(id, data = this.data) {
    return data.texts.get(id) ?? '';
  }

  // PNG yolu; dosya yoksa null (istemci boş kutu gösterir)
  iconUrl(sub, file) {
    return this.data.icons.has(`${sub}/${file}`.toLowerCase()) ? `/icons/${sub}/${file}` : null;
  }

  // İkon kaynağı: önce uzantı, yoksa temel kayıt. Kategori 1..3 için ilk grup iki hane.
  itemIcon(fullId, b, e) {
    const id = e.dwIDIcon || b.dwIDIcon;
    if (!id) return null;
    const category = Math.floor(fullId / 1e9);
    const file = `T_itemicon_${pad(Math.floor(id / 1e7), category ? 2 : 1)}_${pad(Math.floor(id / 1000) % 10000, 4)}_${pad(Math.floor(id / 10) % 100, 2)}_${id % 10}.PNG`;
    return this.iconUrl('item', file);
  }

  cached(key, build) {
    if (this.cache.has(key)) return this.cache.get(key);
    const value = build();
    if (this.cache.size >= CACHE_LIMIT) this.cache.clear();
    this.cache.set(key, value);
    return value;
  }

  // entry: {id, count?, durabilityPercent?, durability? (ham), flag?, expiration?}; context: equipment | inventory | warehouse
  item(entry, context, profile = '') {
    if (!this.ensure()) return { ok: false, error: this.error };
    const num = (v, max) => (v === undefined || v === null || v === '' || !Number.isFinite(Number(v)) ? null : Math.max(0, Math.min(max, Math.trunc(Number(v)))));
    const id = Number(entry.id);
    const count = Math.max(1, Math.trunc(Number(entry.count) || 1));
    const instance = {
      percent: num(entry.durabilityPercent, 100),
      raw: num(entry.durability, 65535),
      flag: num(entry.flag, 65535) ?? 0,
      expiration: num(entry.expiration, 0xffffffff) ?? 0,
    };
    const ctx = ['equipment', 'inventory', 'warehouse'].includes(context) ? context : 'inventory';
    // Takılı set: 14 ekipman yuvasının eşya ID'leri (dizi ya da "id,id,..") ve üzerine gelinen yuva.
    // Yalnızca ekipman bağlamında ve set grubundaki (101+) eşyada anahtara girer; aynı ID'li envanter kopyası set göstermez.
    instance.equipment = null;
    instance.slot = null;
    const data = this.dataset(profile);
    const pKey = data === this.data1298 ? '1298:' : '';
    const group = data.basics.get(Math.floor(id / 1000) * 1000)?.byNeedRace ?? 0;
    const slot = num(entry.slot, EQUIPMENT_SLOTS - 1);
    const list = Array.isArray(entry.equipment) ? entry.equipment : typeof entry.equipment === 'string' ? entry.equipment.split(',') : null;
    if (ctx === 'equipment' && group > 100 && list && slot !== null) {
      const equipment = Array.from({ length: EQUIPMENT_SLOTS }, (_, i) => num(list[i], 0xffffffff) ?? 0);
      if (equipment[slot] === id) Object.assign(instance, { equipment, slot });
    }
    return this.cached(`${pKey}i:${id}:${ctx}:${count}:${instance.percent}:${instance.raw}:${instance.flag}:${instance.expiration}:${instance.slot}:${instance.equipment ?? ''}`,
      () => this.buildItem(id, ctx, count, instance, data));
  }

  buildItem(id, context, count, instance, data = this.data) {
    if (!Number.isSafeInteger(id) || id <= 0) return { ok: false, id, error: 'Geçersiz eşya' };
    const basicId = Math.floor(id / 1000) * 1000;
    const extId = Math.floor(id / 1e9) * 1000 + (id % 1000);
    const b = data.basics.get(basicId);
    const e = b && (data.extExact?.get(id) ?? data.exts.get(b.byExtIndex)?.get(extId));
    if (!b || !e || (e.dwBaseID !== 0 && e.dwBaseID !== basicId)) return { ok: false, id, error: 'Eşya Data.db\'de yok' };

    const r = e.byMagicOrRare;
    const t = (tid) => this.text(tid, data);
    const color = ((b.byNeedRace + 0x9b) & 255) < 99 ? (r === 11 ? '#ff83a6' : '#d20000') : RARITY_COLOR[r] ?? '#ffffff';
    const reverseLevel = r === 11 ? e.dwEffectID1 % 100 : 0;

    // Ad: benzersizlerde uzantı başlığı, diğerlerinde (+N) eki
    let name = b.szName;
    if ([3, 4, 6, 12].includes(r)) name = e.szHeader;
    else if (r === 11) name += reverseLevel ? `(+${reverseLevel})` : '';
    else if (![7, 8, 9].includes(r)) name += e.dwID % 10 ? `(+${e.dwID % 10})` : r === 0 ? '' : '(+10)';
    if (basicId === 900000000) name = `${count} ${b.szName}`; // Noah

    // İkon köşe yazıları: seviye (+N) ve adet
    let grade = '';
    if (![91, 92, 93, 94].includes(b.byClass) || r === 4) {
      if ([3, 4, 6, 7, 8, 9, 12].includes(r)) grade = e.szHeader.match(/\(([^)]*)\)/)?.[1] ?? '';
      else if (r === 11) grade = reverseLevel ? `+${reverseLevel}` : '';
      else if (e.dwID % 10) grade = `+${e.dwID % 10}`;
      else if (r !== 0) grade = '+10';
    }

    const groups = [];
    const group = (lines, align) => { if (lines.length) groups.push(align ? { align, lines } : { lines }); };
    const line = (tid, value, colorKey = 'normal') => ({ text: format(t(tid), value), color: COLOR[colorKey] });

    // Savaş değerleri
    const combat = [];
    const weapon = b.byAttachPoint !== 20 && ![171, 175, 176].includes(b.byClass);
    const attack = b.siDamage + e.siDamage;
    const defense = b.siDefense + e.siDefense;
    const interval = Math.fround(Math.fround(e.siAttackIntervalPercentage / 100) * b.siAttackInterval);
    if (attack && weapon) combat.push(line(0x11ad, attack));
    if (interval && weapon && b.byExtIndex !== 42) {
      const speed = interval <= 89 ? 0x1199 : interval <= 110 ? 0x1196 : interval <= 130 ? 0x1197 : interval <= 150 ? 0x1198 : 0x119a;
      combat.push({ text: t(speed), color: COLOR.normal });
    }
    if (b.siAttackRange) combat.push(line(0x119b, b.siAttackRange / 10));
    if (e.siHitRate) combat.push(line(0x11b6, e.siHitRate));
    if (e.siEvationRate) combat.push(line(0x11a3, e.siEvationRate));
    if (defense) combat.push(line(0x11ae, defense));
    group(combat);

    // Bonuslar
    group(BONUSES.filter(([f]) => e[f]).map(([f, tid, c]) => line(tid, e[f], c)));

    // Gereksinimler (karakter statı bilinmediği için yalnızca gereken değer)
    const req = [];
    if (b.byNeedClass) req.push({ text: ` -${t(b.byNeedClass >= 1 && b.byNeedClass <= 12 ? 0x517 + b.byNeedClass : 0x596)}`, color: COLOR.normal });
    if (b.siWeight) req.push(line(0x11c9, b.siWeight / 10));
    for (const [bf, ef, tid, baseGuard] of REQUIREMENTS) {
      const needed = b[bf] + e[ef];
      if ((!baseGuard || b[bf] !== 0) && needed > 0) req.push({ text: format(t(tid), needed, '').trimEnd(), color: COLOR.normal });
    }
    group(req);

    // Set_Item bonusları (istemci sırası: takılı set, PVP/PVE, cospre / tekil eşya)
    group(this.setLines(b, instance.equipment, instance.slot));
    group(this.pvpLines(b, e));
    group(this.cospreLines(id, b, e));

    // Yükseltme / benzersiz derece
    const gradeValue = b.byGrade + e.bySoulBind;
    const unique = [4, 12].includes(r);
    let gradeText;
    if (unique) gradeText = { 4: 0x11d1, 31: 0x7666, 32: 0x7667, 33: 0x7668, 34: 0x7669, 35: 0x11e8, 37: 0x7667, 38: 0x7669, 255: 0x766a }[gradeValue] ?? 0x11e9;
    else if ([5, 11].includes(r)) gradeText = { 1: 0x11d2, 2: 0x11d3, 3: 0x11d4, 4: Math.floor(basicId / 1e9) === Math.floor(e.dwID / 1000) && e.dwID % 1000 > 10 ? 0x11e6 : 0x11d4, 5: 0x11e7, 7: 0x11d3, 8: 0x11d4 }[gradeValue];
    if (gradeText) {
      const gradeColor = unique ? (gradeValue === 35 ? '#ffad4d' : '#dcc77c') : '#7fff00';
      group(t(gradeText).split(/(?=\()/).map((s) => ({ text: s.trim(), color: gradeColor })), 'center');
    }

    // Durum (bağlı/mühürlü/kiralık, süre sonu) ve ticaret kısıtlaması
    group(instanceLines(b.byNeedRace, instance.flag, instance.expiration).map((text) => ({ text, color: '#b7eb7c' })), 'center');
    group(restriction(id, b.byNeedRace, instance.flag).map((text) => ({ text, color: '#b7eb7c' })), 'center');

    const maxDurability = b.siMaxDurability + e.siMaxDurability;
    const known = instance.raw !== null || instance.percent !== null;
    const durability = instance.raw !== null ? Math.min(instance.raw, maxDurability)
      : instance.percent !== null ? Math.round((maxDurability * instance.percent) / 100) : maxDurability;
    let percent = maxDurability > 0 ? Math.trunc((durability / maxDurability) * 100) : 0;
    if (durability !== 0 && percent === 0) percent = 1;

    const hasDurability = maxDurability > 1 && b.byClass !== 255;
    // En altta: NPC satış ve RPR fiyatı [ Premiumlu : ... Premiumsuz : ... ]
    const normal = prices(b, e, maxDurability, known ? durability : null, false);
    const premium = prices(b, e, maxDurability, known ? durability : null, true);
    const both = (p, n) => `[ Premiumlu : ${noah(p)}  Premiumsuz : ${noah(n)} ]`;
    const priceLines = [{ text: `NPC Satış Fiyatı ${both(premium.sale, normal.sale)}`, color: '#f0d386' }];
    if ([1, 3].includes(b.byContable) && count > 1) priceLines.push({ text: `Toplam (${count}) ${both(premium.sale * count, normal.sale * count)}`, color: '#f0d386' });
    if (!normal.repairable) priceLines.push({ text: 'RPR Fiyatı : Tamir edilemez', color: '#b7b7b7' });
    else if (normal.repair === null) priceLines.push({ text: 'RPR Fiyatı : Dayanıklılık bilinmiyor', color: '#b7b7b7' });
    else priceLines.push({ text: `RPR Fiyatı ${both(premium.repair, normal.repair)}`, color: '#f0d386' });

    const lines = [...groups, { lines: priceLines }].flatMap((g) => g.lines.map((l) => l.text));
    return {
      ok: true,
      id,
      icon: this.itemIcon(id, b, e),
      grade,
      gradeColor: color,
      count: [1, 3].includes(b.byContable) ? count : null,
      twoHanded: b.byAttachPoint === 3 || b.byAttachPoint === 4, // 3: sağ elde çift el, 4: sol elde çift el (karşı eli kapatır)
      title: CONTEXT_TITLE[context] ? t(CONTEXT_TITLE[context]) : '',
      name,
      color,
      rarity: t(RARITY_TEXT[r]),
      type: t(TYPE_TEXT[b.byClass]),
      durability: maxDurability !== 1 && b.byClass !== 255
        ? { text: `${t(0x1206)} : ${durability} / ${maxDurability} (${percent}%)`, percent, low: percent < 25 }
        : null,
      groups,
      remark: String(b.szRemark ?? '').replace(/\|/g, '\n').trim(),
      prices: priceLines,
      broken: known && hasDurability && durability === 0, // dayanıklılık 0: ikon yanık gösterilir
      wide: lines.some((s) => s.length > 40),
    };
  }

  // Set_Item kaydının bonus satırları: sıfır değer satır üretmez; seçicili alan yalnızca seçici eşleşirse yazılır.
  // Ağırlık float32 x 0.1 sonrası sıfıra doğru kırpılır.
  bonusLines(record, fields) {
    const short = (offset) => record.values[(offset - SET_FIRST) / 2] ?? 0;
    const lines = [];
    for (const [offset, tid, colorKey, transform, selector, selectorValue] of fields) {
      const raw = short(offset);
      if (!raw || (selector != null && short(selector) !== selectorValue)) continue;
      const value = transform === 'weight' ? Math.trunc(f32(f32(raw) * f32(0.1))) : raw;
      lines.push({ text: format(this.text(tid), value), color: COLOR[colorKey] });
    }
    return lines;
  }

  // Takılı set (grup 101+): yalnızca üzerine gelinen eşya o ekipman yuvasındaysa. Anahtar grup * 10000 + yuva maskesi
  // (yuva i için bit i <= 4 ? i : i - 1; 4 ve 5 aynı biti paylaşır). Tam maske kaydı yoksa bölüm hiç çıkmaz (alt maskeye düşülmez).
  // Satırlar: set adı (seçici A = 5 ise yazılmaz), set parçaları (takılı rol sarı, diğerleri gri), set bonusları.
  setLines(b, equipment, slot) {
    const group = b.byNeedRace;
    if (group <= 100 || !equipment || slot === null) return [];
    let slotMask = 0;
    let roleMask = 0;
    equipment.forEach((itemId, i) => {
      const worn = itemId && this.data.basics.get(Math.floor(itemId / 1000) * 1000);
      if (worn?.byNeedRace !== group) return;
      slotMask |= 1 << (i > 4 ? i - 1 : i);
      roleMask |= 1 << ((worn.byAttachPoint % 100) & 31);
    });
    const record = this.data.setItems.get(group * 10000 + slotMask);
    if (!record) return [];
    const lines = [];
    if (record.values[(0x3e - SET_FIRST) / 2] !== 5) lines.push({ text: record.name, color: COLOR.setTitle });
    for (const [role, name] of this.data.setMembers.get(group) ?? []) {
      lines.push({ text: name, color: roleMask & (1 << (role & 31)) ? COLOR.setWorn : COLOR.setMissing });
    }
    return [...lines, ...this.bonusLines(record, SET_BONUSES)];
  }

  // PVP/PVE (grup 200+): anahtar grup * 10000 + takılma noktası; ardından (kayıt olmasa da) uzantının skill adı
  pvpLines(b, e) {
    if (b.byNeedRace < 200) return [];
    const record = this.data.setItems.get(b.byNeedRace * 10000 + b.byAttachPoint);
    const lines = record ? this.bonusLines(record, PVP_BONUSES) : [];
    const category = Math.floor(e.dwBaseID / 100000000);
    const skill = (category === 2 || (category === 3 && [4, 6, 12].includes(e.byMagicOrRare))) && this.data.skills.get(e.dwEffectID1);
    if (skill) lines.push({ text: skill.szName, color: COLOR.skill });
    return lines;
  }

  // Cospre / tekil eşya (kostüm): nadirlik 8/9 ya da 4 + takılma noktası 113, kategori uzantıyla eşleşmeli; anahtar tam eşya ID'si
  cospreLines(id, b, e) {
    const r = e.byMagicOrRare;
    if (!([8, 9].includes(r) || (r === 4 && b.byAttachPoint === 113)) || Math.floor(b.dwID / 1e9) !== Math.floor(e.dwID / 1000)) return [];
    const record = this.data.setItems.get(b.dwID + (e.dwID % 1000));
    return record ? this.bonusLines(record, COSPRE_BONUSES) : [];
  }

  // Sınıfın kullanabileceği skill'ler (kimlik / 1000 = sınıf kodu): asistan ayarlarındaki seçim listesi
  classSkills(classId, profile = '') {
    if (!this.ensure()) return [];
    const data = this.dataset(profile);
    const pKey = data === this.data1298 ? '1298:' : '';
    return this.cached(`${pKey}c:${classId}`, () => {
      const list = [];
      for (const s of data.skills.values()) {
        if (Math.floor(s.dwID / 1000) !== classId) continue;
        const res = s.icon_resource_id;
        list.push({
          id: s.dwID, name: s.szName, level: s.iNeedLevel, mp: s.iExhaustMSP, target: s.iTarget,
          cast: s.cast_time / 10, recast: s.recast_time / 10, type: s.primary_skill_type, range: s.valid_distance, buffType: Number(s.buffType) || 0, healAmount: Number(s.healAmount) || 0, hotAmount: Number(s.hotAmount) || 0,
          emote: s.consumed_item_id === EMOTICON_ITEM, // ifade (Wink, Cold, ...): buff listelerinde gösterilmez
          tree: Math.floor((s.dwID % 1000) / 100), // 0 temel, 5-7 meslek ağaçları, 8 usta
          icon: this.iconUrl('skill', `T_skillicon_${pad(res % 100, 2)}_${Math.floor(res / 100)}.png`),
        });
      }
      return list.sort((a, b) => a.level - b.level || a.id - b.id);
    });
  }

  skill(id, profile = '') {
    if (!this.ensure()) return { ok: false, error: this.error };
    id = Number(id);
    const data = this.dataset(profile);
    const pKey = data === this.data1298 ? '1298:' : '';
    return this.cached(`${pKey}s:${id}`, () => {
      const s = data.skills.get(id);
      if (!s) return { ok: false, id, error: 'Skill Data.db\'de yok' };
      const t = (tid) => this.text(tid, data);
      const res = s.icon_resource_id;
      const itemName = (itemId) => data.basics.get(itemId)?.szName ?? String(itemId);
      return {
        ok: true,
        id,
        icon: this.iconUrl('skill', `T_skillicon_${pad(res % 100, 2)}_${Math.floor(res / 100)}.png`),
        name: s.szName,
        lines: [
          s.szDesc,
          s.iExhaustMSP ? format(t(0x10e3), s.iExhaustMSP) : t(0x10e0),
          format(t(0x10e4), s.iNeedLevel),
          format(t(0x10e7), t(SKILL_TARGET[s.required_item_id] ?? 0x10e8)),
          s.consumed_item_id ? format(t(0x10e9), itemName(s.consumed_item_id)) : t(0x10ea),
        ].filter(Boolean),
      };
    });
  }
}

module.exports = { Tooltips };
