'use strict';

// Görev, başarım / unvan ve dönüşüm verisi (Data.db). İlk istekte salt okunur yüklenir, bir süre kullanılmazsa atılır.
// Kolon anlamları eski ManagerApp Tools/SyncTables.py ve ExportNativeAchievements.py'den:
//   Quest_Helper: id = paketlerdeki yardımcı satır kimliği, _003 seviye, _007 sınıf ailesi (5 hepsi), _008 ulus (3 hepsi),
//     _011 NPC, _012 görev, _013 satırın uygulandığı görev durumu, _016 Item_Exchange, _019 Quest_guide
//   Item_Exchange: _002 tür (10/12/30/32 yaratık öldürme: item_count_1 Quest_Monster_Exchange anahtarı), item 1-5 girdi, 6-10 ödül
//   Quest_Monster_Exchange: 4 grup, grup g için taban 2+9g: yaratık SSID'leri taban+2v (v 0..3), gereken sayı taban+8
//   ACHIEVE_main kategori 1 savaş (ACHIEVE_war c003/c004), 2 yaratık (ACHIEVE_mon c007/c012), 3 bileşik (ACHIEVE_com), 4 genel
//   (ACHIEVE_normal c002); ACHIEVE_title c003..c027 = 25 özellik (metin 37201+i)

const fs = require('fs');
const path = require('path');
const emitWarning = process.emitWarning;
process.emitWarning = (warning, ...rest) => (String(warning).includes('SQLite') ? undefined : emitWarning.call(process, warning, ...rest));
const { DatabaseSync } = require('node:sqlite');
process.emitWarning = emitWarning;

const IDLE_MS = 10 * 60 * 1000;
const MONSTER_TYPES = new Set([10, 12, 30, 32]);
const CATEGORY = { 1: 'Savaş', 2: 'Yaratık', 3: 'Bileşik', 4: 'Genel' };

function classFamily(classId) {
  const c = Number(classId) % 100;
  if ([1, 5, 6].includes(c)) return 1;
  if ([2, 7, 8].includes(c)) return 2;
  if ([3, 9, 10].includes(c)) return 3;
  if ([4, 11, 12].includes(c)) return 4;
  if ([13, 14, 15].includes(c)) return 5;
  return 0;
}

const signed16 = (v) => (v > 32767 ? v - 65536 : v);

class ProgressData {
  constructor({ gameData }) {
    this.gameData = gameData;
    this.data = null;
    this.data1298 = null;
    this.idleTimer = null;
  }

  reset() {
    this.data = null;
    this.data1298 = null;
  }

  ensure() {
    clearTimeout(this.idleTimer);
    this.idleTimer = setTimeout(() => this.reset(), IDLE_MS);
    this.idleTimer.unref?.();
    if (this.data) return this.data;
    const db = new DatabaseSync(this.gameData.file, { readOnly: true });
    try {
      const has = (t) => !!db.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?").get(t);
      const all = (sql) => db.prepare(sql).all();
      const text = new Map(all('SELECT dwID, szText FROM Texts_us WHERE dwID BETWEEN 37201 AND 37231').map((r) => [r.dwID, r.szText]));
      const itemNames = new Map(all('SELECT dwID, szName FROM Item_Org_us').map((r) => [r.dwID, r.szName]));
      const mobNames = new Map(all('SELECT dwID, szName FROM mob_us').map((r) => [r.dwID, r.szName]));
      const npcNames = new Map(all('SELECT dwID, szName FROM NPC_us').map((r) => [r.dwID, r.szName]));
      const itemName = (id) => itemNames.get(id) || itemNames.get(Math.floor(id / 1000) * 1000) || '';

      const helpers = new Map(); // görev -> satırlar
      if (has('Quest_Helper')) {
        for (const r of all('SELECT id, stored_parameter_003 AS level, stored_parameter_007 AS classKey, stored_parameter_008 AS nation,'
          + ' stored_parameter_011 AS npc, stored_parameter_012 AS quest, stored_parameter_013 AS status, stored_parameter_016 AS exchange,'
          + ' stored_parameter_019 AS guide FROM Quest_Helper ORDER BY id')) {
          if (!helpers.has(r.quest)) helpers.set(r.quest, []);
          helpers.get(r.quest).push(r);
        }
      }
      const guides = new Map(has('Quest_guide_us') ? all('SELECT * FROM Quest_guide_us').map((r) => [r.record_id, r]) : []);
      const exchanges = new Map(has('Item_Exchange') ? all('SELECT * FROM Item_Exchange').map((r) => [r.id, r]) : []);
      const monsterGroups = new Map();
      if (has('Quest_Monster_Exchange')) {
        const cols = db.prepare('PRAGMA table_info(Quest_Monster_Exchange)').all().map((c) => c.name);
        const col = (n) => cols.find((c) => c.endsWith('_' + String(n).padStart(3, '0')));
        for (const r of all('SELECT * FROM Quest_Monster_Exchange')) {
          const groups = [];
          for (let g = 0; g < 4; g++) {
            const base = 2 + 9 * g;
            const monsters = [];
            for (let v = 0; v < 4; v++) {
              const ssid = r[col(base + 2 * v)];
              if (ssid > 0) monsters.push(ssid);
            }
            groups.push({ monsters, count: r[col(base + 8)] || 0 });
          }
          monsterGroups.set(r.id, groups);
        }
      }
      const questNpcNames = new Map(has('Quest_Npc_Desc_us') ? all('SELECT stored_parameter_002 AS ssid, text_007 AS name FROM Quest_Npc_Desc_us').map((r) => [r.ssid, r.name]) : []);

      // Başarımlar
      const achievements = [];
      const titles = [];
      if (has('ACHIEVE_main')) {
        const byId = (t) => new Map(has(t) ? all(`SELECT * FROM ${t}`).map((r) => [r.c000, r]) : []);
        const war = byId('ACHIEVE_war'), mon = byId('ACHIEVE_mon'), com = byId('ACHIEVE_com'), normal = byId('ACHIEVE_normal');
        for (const r of all('SELECT * FROM ACHIEVE_main ORDER BY id')) {
          let goals = [0, 0];
          if (r.category === 1 && war.has(r.id)) goals = [war.get(r.id).c003, war.get(r.id).c004];
          else if (r.category === 2 && mon.has(r.id)) goals = [mon.get(r.id).c007, mon.get(r.id).c012];
          else if (r.category === 3 && com.has(r.id)) goals = [1, 1];
          else if (r.category === 4 && normal.has(r.id)) goals = [normal.get(r.id).c002, -1];
          achievements.push({
            id: r.id, title: r.title, description: r.description, category: r.category, categoryName: CATEGORY[r.category] || '',
            score: r.score, rewardItemId: r.rewardItemId, rewardCount: r.rewardCount, rewardName: r.rewardItemId ? itemName(r.rewardItemId) : '',
            duration: r.duration, timed: r.section === 4, visibility: r.visibility, goals,
          });
        }
        if (has('ACHIEVE_title')) {
          const main = new Map(achievements.map((a) => [a.id, a]));
          for (const r of all('SELECT * FROM ACHIEVE_title ORDER BY id')) {
            const bonuses = [];
            for (let i = 0; i < 25; i++) {
              const v = signed16(r['c' + String(i + 3).padStart(3, '0')] || 0);
              if (v) bonuses.push((text.get(37201 + i) || `#${i}: %d`).replace('%d', v).replace('%%', '%'));
            }
            const a = main.get(r.achievementId);
            titles.push({ id: r.id, name: r.name, achievementId: r.achievementId, achievement: a ? a.title : '', requirement: a ? a.description : '', bonuses });
          }
        }
      }

      const disguises = has('DisguiseRing_us')
        ? all('SELECT * FROM DisguiseRing_us ORDER BY record_id').map((r) => ({
          id: r.record_id, name: r.display_name, level: r.transform_type, skillId: r.skill_id, itemId: r.item_id,
          itemName: itemName(r.item_id), description: r.description,
        }))
        : [];

      // NPC / görev penceresi metinleri: konuşma (Quest_Talk_us), menü (Quest_Menu_us), yaratık / NPC bilgisi (Quest_Npc_Desc_us)
      const talks = new Map(has('Quest_Talk_us') ? all('SELECT dwID, szTalk FROM Quest_Talk_us').map((r) => [r.dwID, r.szTalk]) : []);
      const menus = new Map(has('Quest_Menu_us') ? all('SELECT dwID, szMenu FROM Quest_Menu_us').map((r) => [r.dwID, r.szMenu]) : []);
      const npcDescs = new Map(has('Quest_Npc_Desc_us') ? all('SELECT * FROM Quest_Npc_Desc_us').map((r) => [r.id, r]) : []);
      const sysText = new Map(all('SELECT dwID, szText FROM Texts_us WHERE dwID BETWEEN 7420 AND 7445').map((r) => [r.dwID, r.szText]));
      this.data = { helpers, guides, exchanges, monsterGroups, questNpcNames, mobNames, npcNames, itemNames, achievements, titles, disguises,
        talks, menus, npcDescs, sysText };
      this.data1298 = this.load1298(this.data);
      return this.data;
    } finally {
      db.close();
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
      const itemNames = new Map(base.itemNames);
      const itemsJson = readJson('items.json');
      if (itemsJson && typeof itemsJson === 'object') {
        for (const [k, v] of Object.entries(itemsJson)) {
          const id = Number(k);
          if (Number.isSafeInteger(id) && v?.name) itemNames.set(id, String(v.name));
        }
      }
      const talks = new Map();
      const menus = new Map();
      const contents = new Map();
      const questsJson = readJson('quests.json');
      if (questsJson && typeof questsJson === 'object') {
        for (const [k, v] of Object.entries(questsJson.talk || {})) {
          const id = Number(k);
          if (Number.isSafeInteger(id) && typeof v === 'string') talks.set(id, v.replace(/\|/g, '\n'));
        }
        for (const [k, v] of Object.entries(questsJson.menu || {})) {
          const id = Number(k);
          if (Number.isSafeInteger(id) && typeof v === 'string') menus.set(id, v.replace(/\|/g, '\n'));
        }
        for (const [k, v] of Object.entries(questsJson.content || {})) {
          const id = Number(k);
          if (Number.isSafeInteger(id) && v && typeof v === 'object') contents.set(id, v);
        }
      }
      const disguises = [];
      const skillsJson = readJson('skills.json');
      if (skillsJson?.disguise && typeof skillsJson.disguise === 'object') {
        for (const [k, v] of Object.entries(skillsJson.disguise)) {
          const id = Number(k);
          if (!Number.isSafeInteger(id) || !v) continue;
          const itemId = Number(v.item) || 0;
          disguises.push({
            id,
            name: String(v.name ?? ''),
            level: Number(v.level) || 0,
            skillId: Number(v.skill) || 0,
            itemId,
            itemName: itemNames.get(itemId) || itemNames.get(Math.floor(itemId / 1000) * 1000) || '',
            description: String(v.note ?? ''),
          });
        }
        disguises.sort((a, b) => a.id - b.id);
      }
      return { itemNames, talks, menus, contents, disguises };
    } catch (err) {
      console.warn(`[progress] 1298 görev verisi yüklenemedi: ${err.message}`);
      return null;
    }
  }

  itemName(id, names = this.data.itemNames) {
    return names.get(id) || names.get(Math.floor(id / 1000) * 1000) || `#${id}`;
  }

  // Etkin görevlerin bilgisi: ad, açıklama, öldürme hedefleri, toplanacak eşyalar, ödüller (sınıf ailesi / ulusa göre satır)
  quests(ids, classId, nation, profile = '') {
    const d = this.ensure();
    if (profile === 'ko_1298' && this.data1298) {
      const out = {};
      for (const id of ids) {
        const c = this.data1298.contents.get(id);
        if (!c) { out[id] = null; continue; }
        out[id] = {
          title: String(c.name || `Görev ${id}`),
          available: String(c.desc || '').replace(/\|/g, '\n'),
          accepted: String(c.desc || '').replace(/\|/g, '\n'),
          minLevel: Number(c.need_level) || 0,
          maxLevel: 0,
          npc: '',
          kills: [],
          items: [],
          rewards: c.reward ? String(c.reward).split('|').map((s) => s.trim()).filter(Boolean).map((name) => ({ id: 0, name, count: 1 })) : [],
        };
      }
      return out;
    }
    const family = classFamily(classId);
    const out = {};
    for (const id of ids) {
      const rows = (d.helpers.get(id) || []).filter((r) => (r.classKey === family || r.classKey === 5) && (r.nation === Number(nation) || r.nation === 3));
      const pick = rows.find((r) => r.status === 1 && r.guide > 0) || rows.find((r) => r.guide > 0) || rows[0];
      if (!pick) { out[id] = null; continue; }
      const guide = d.guides.get(pick.guide);
      const npcRow = rows.find((r) => r.npc > 0);
      const info = {
        title: guide?.quest_title || `Görev ${id}`,
        available: guide?.available_description || '',
        accepted: guide?.accepted_description || '',
        minLevel: guide?.minimum_level || pick.level || 0,
        maxLevel: guide?.maximum_level || 0,
        npc: npcRow ? d.npcNames.get(npcRow.npc) || d.questNpcNames.get(npcRow.npc) || '' : '',
        kills: [], items: [], rewards: [],
      };
      const exchangeRow = rows.find((r) => r.status === 1 && r.exchange > 0) || rows.find((r) => r.exchange > 0);
      const ex = exchangeRow ? d.exchanges.get(exchangeRow.exchange) : null;
      if (ex) {
        if (MONSTER_TYPES.has(ex.stored_parameter_002)) {
          (d.monsterGroups.get(ex.item_count_1) || []).forEach((g, index) => {
            if (!g.count || !g.monsters.length) return;
            const names = [...new Set(g.monsters.map((m) => d.questNpcNames.get(m) || d.mobNames.get(m) || `#${m}`))];
            info.kills.push({ index, names, count: g.count });
          });
        } else {
          for (let n = 1; n <= 5; n++) {
            const item = ex[`item_id_${n}`], count = ex[`item_count_${n}`];
            if (item > 0) info.items.push({ id: item, name: this.itemName(item), count });
          }
        }
        for (let n = 6; n <= 10; n++) {
          const item = ex[`item_id_${n}`], count = ex[`item_count_${n}`];
          if (item > 0) info.rewards.push({ id: item, name: this.itemName(item), count });
        }
      }
      out[id] = info;
    }
    return out;
  }

  // Yaratık adları (Data.db mob_us): Savaş → Atak yaratık filtresi
  //   ids verilirse o kimliklerin adları, q verilirse adında q geçen ilk 40 yaratık (ad sırasıyla)
  monsters({ ids = [], q = '' } = {}) {
    const d = this.ensure();
    const name = (id) => d.mobNames.get(id) || d.questNpcNames.get(id) || d.npcNames.get(id) || null;
    const out = { names: {}, results: [] };
    for (const id of ids) out.names[id] = name(id);
    const query = String(q || '').trim().toLocaleLowerCase('tr');
    if (query.length >= 2) {
      const seen = new Set();
      for (const [id, n] of d.mobNames) {
        if (!n || !n.toLocaleLowerCase('tr').includes(query)) continue;
        // Aynı adlı türler (farklı seviye / doğuş) tek satırda değil: kimlik ayrı listelenir, ad + kimlik gösterilir
        if (seen.has(id)) continue;
        seen.add(id);
        out.results.push({ id, name: n });
        if (out.results.length >= 40) break;
      }
      out.results.sort((a, b) => a.name.localeCompare(b.name) || a.id - b.id);
    }
    return out;
  }

  // NPC / görev penceresi metinleri (Manager kimlik gönderir, metinler Data.db'den)
  dialog({ talk, menus = [], guides = [], items = [], mobs = [], npcs = [], desc, profile = '' }) {
    const d = this.ensure();
    const d1298 = profile === 'ko_1298' ? this.data1298 : null;
    const talkMap = d1298 ? d1298.talks : d.talks;
    const menuMap = d1298 ? d1298.menus : d.menus;
    const names = d1298 ? d1298.itemNames : d.itemNames;
    const out = { talk: talk ? talkMap.get(talk) ?? null : null, menus: {}, guides: {}, items: {}, mobs: {}, npcs: {}, desc: null, texts: {} };
    for (const id of menus) out.menus[id] = menuMap.get(id) ?? null;
    for (const id of guides) {
      const g = d.guides.get(id);
      if (g) out.guides[id] = { title: g.quest_title, available: g.available_description, accepted: g.accepted_description, minLevel: g.minimum_level };
    }
    const virtual = { 900000000: 'Noah', 900001000: 'EXP', 900004000: 'Rastgele ödül', 900016000: 'Premium EXP' };
    for (const id of items) out.items[id] = virtual[id] || this.itemName(id, names);
    for (const id of mobs) out.mobs[id] = d.questNpcNames.get(id) || d.mobNames.get(id) || d.npcNames.get(id) || `#${id}`;
    for (const id of npcs) out.npcs[id] = d.npcNames.get(id) || d.questNpcNames.get(id) || `#${id}`;
    if (desc) {
      const r = d.npcDescs.get(desc);
      if (r) out.desc = { ssid: r.stored_parameter_002, name: r.text_007, description: r.text_008, location: r.text_010, zone: r.stored_parameter_005 };
    }
    for (const [id, text] of d.sysText) out.texts[id] = text;
    return out;
  }

  achievements() {
    const d = this.ensure();
    return { achievements: d.achievements, titles: d.titles };
  }

  disguises(profile = '') {
    const d = this.ensure();
    return profile === 'ko_1298' && this.data1298?.disguises?.length ? this.data1298.disguises : d.disguises;
  }
}

module.exports = { ProgressData };
