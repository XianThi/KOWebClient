'use strict';

// Görsel VE / VEYA (AND / OR) Koşul Değerlendirme Motoru.
// Hem şablon önkoşulları (preconditions), hem adım içi koşullar / dallanma (branch),
// hem de Dry-Run uygunluk önizlemesi ve Faz 5.3 olay tetikleyicileri tarafından kullanılır.

const FIELD_META = {
  stage:           { label: 'Oyun Aşaması', type: 'string' },
  level:           { label: 'Seviye (Lv)', type: 'number' },
  zone:            { label: 'Bölge ID (Zone)', type: 'number' },
  zoneName:        { label: 'Bölge Adı', type: 'string' },
  class:           { label: 'Sınıf', type: 'string' },
  classGroup:      { label: 'Sınıf Grubu (priest/warrior/rogue/mage)', type: 'string' },
  race:            { label: 'Irk', type: 'string' },
  nation:          { label: 'Ulus (Karus / El Morad)', type: 'string' },
  gold:            { label: 'Üzerindeki Noah', type: 'number' },
  hpPercent:       { label: 'HP Yüzdesi (%)', type: 'number' },
  mpPercent:       { label: 'MP Yüzdesi (%)', type: 'number' },
  invFree:         { label: 'Envanter Boş Yuva', type: 'number' },
  invUsed:         { label: 'Envanter Dolu Yuva', type: 'number' },
  weightPercent:   { label: 'Ağırlık Yüzdesi (%)', type: 'number' },
  inParty:         { label: 'Partide mi', type: 'boolean' },
  isPartyLeader:   { label: 'Parti Lideri mi', type: 'boolean' },
  partyCount:      { label: 'Parti Kişi Sayısı', type: 'number' },
  botRunning:      { label: 'Bot Çalışıyor mu', type: 'boolean' },
  dead:            { label: 'Ölü mü', type: 'boolean' },
  profile:         { label: 'Protokol Profili (ko_1298 / usko_modern)', type: 'string' },
  hasItem:         { label: 'Envanterde Eşya Var (ItemID)', type: 'item_bool' },
  itemCount:       { label: 'Eşya Adedi (Param: ItemID)', type: 'item_count' },
  skillFreePoints: { label: 'Boş Skill Puanı', type: 'number' },
  hpPotions:       { label: 'HP İksiri Adedi', type: 'number' },
  mpPotions:       { label: 'MP İksiri Adedi', type: 'number' },
  arrows:          { label: 'Ok (Arrow) Adedi', type: 'number' },
  role:            { label: 'Grup Rolü', type: 'string' },
  characterName:   { label: 'Karakter Adı', type: 'string' },
};

const VALID_OPS = new Set(['==', '!=', '>', '>=', '<', '<=', 'contains', 'not_contains', 'in', 'not_in']);

function inferClassGroup(className) {
  const c = String(className || '').toLowerCase();
  if (!c) return '';
  if (/(priest|cleric|shaman|paladin|druid|healer)/.test(c)) return 'priest';
  if (/(rogue|ranger|hunter|assassin|shadow|kasar|arch)/.test(c)) return 'rogue';
  if (/(mage|wizard|sorcerer|magician|arch mage|elemental)/.test(c)) return 'mage';
  if (/(warrior|blade|berserker|knight|master|rookie|barbarian)/.test(c)) return 'warrior';
  if (/(kurian|porutu)/.test(c)) return 'kurian';
  return c;
}

function buildContext(player, { details = null, member = null, event = null } = {}) {
  const info = player?.info || {};
  const w = player?.world || {};
  const party = Array.isArray(w.party) ? w.party : [];
  const selfMember = party.find((pm) => pm.id === w.selfId);
  const invTotal = info.inventoryTotal || 28;
  const invUsed = info.inventoryUsed || 0;
  const inventory = Array.isArray(details?.inventory)
    ? details.inventory
    : (Array.isArray(info.inventory) ? info.inventory : []);
  const itemCounts = new Map();
  for (const it of inventory) {
    if (!it || !it.id) continue;
    const id = Number(it.id);
    const cnt = Math.max(1, Number(it.count) || 1);
    itemCounts.set(id, (itemCounts.get(id) || 0) + cnt);
  }
  const skillPoints = Array.isArray(w.skillPoints) ? w.skillPoints : [];
  const isKo1298 = !!(w.isKo1298 || w.navigation?.profile === 'ko_1298');
  return {
    stage: player?.stage || 'Offline',
    level: Number(info.level || w.level || 0),
    zone: w.zone != null ? Number(w.zone) : -1,
    zoneName: String(w.zoneName || ''),
    class: String(info.class || ''),
    classGroup: inferClassGroup(info.class),
    race: String(info.race || ''),
    nation: String(info.nation || ''),
    gold: Number(info.gold || 0),
    hpPercent: info.maxHp > 0 ? Math.round((info.hp / info.maxHp) * 1000) / 10 : 0,
    mpPercent: info.maxMp > 0 ? Math.round((info.mp / info.maxMp) * 1000) / 10 : 0,
    invFree: Math.max(0, invTotal - invUsed),
    invUsed,
    weightPercent: info.maxWeight > 0 ? Math.round((info.weight / info.maxWeight) * 1000) / 10 : 0,
    inParty: party.length > 0,
    isPartyLeader: !!selfMember?.leader,
    partyCount: party.length,
    botRunning: !!w.assistant?.running,
    dead: !!w.dead,
    profile: isKo1298 ? 'ko_1298' : 'usko_modern',
    skillFreePoints: Number(skillPoints[0] || 0),
    hpPotions: Number(info.hpPotions || 0),
    mpPotions: Number(info.mpPotions || 0),
    arrows: Number(info.arrows || 0),
    role: String(member?.role || ''),
    characterName: String(info.characterName || member?.characterName || player?.name || ''),
    itemCounts,
    inventoryKnown: inventory.length > 0 || !!details,
    event: event || {},
  };
}

function normalizeGroup(raw, depth = 0) {
  if (!raw || typeof raw !== 'object' || depth > 6) return { logic: 'AND', rules: [] };
  const logic = String(raw.logic || 'AND').toUpperCase() === 'OR' ? 'OR' : 'AND';
  const list = Array.isArray(raw.rules) ? raw.rules : [];
  const rules = [];
  for (const item of list) {
    if (!item || typeof item !== 'object') continue;
    if (Array.isArray(item.rules)) {
      const sub = normalizeGroup(item, depth + 1);
      if (sub.rules.length) rules.push(sub);
      continue;
    }
    const field = String(item.field || '').trim();
    if (!field || !FIELD_META[field]) continue;
    const op = VALID_OPS.has(item.op) ? item.op : '==';
    const rule = { field, op, value: item.value ?? '' };
    if (item.param !== undefined && item.param !== '') rule.param = String(item.param).trim();
    rules.push(rule);
    if (rules.length >= 40) break;
  }
  return { logic, rules };
}

function needsInventoryDetails(group) {
  if (!group || !Array.isArray(group.rules)) return false;
  for (const r of group.rules) {
    if (Array.isArray(r.rules)) {
      if (needsInventoryDetails(r)) return true;
    } else if (r.field === 'hasItem' || r.field === 'itemCount') {
      return true;
    }
  }
  return false;
}

function toBool(v) {
  if (typeof v === 'boolean') return v;
  const s = String(v ?? '').trim().toLowerCase();
  return s === 'true' || s === '1' || s === 'evet' || s === 'yes';
}

function compareValues(actual, op, expected, type) {
  if (type === 'boolean') {
    const a = !!actual;
    const b = toBool(expected);
    return op === '!=' ? a !== b : a === b;
  }
  if (type === 'number' || type === 'item_count') {
    const a = Number(actual);
    if (op === 'in' || op === 'not_in') {
      const set = String(expected ?? '').split(',').map((s) => Number(s.trim())).filter(Number.isFinite);
      const has = set.includes(a);
      return op === 'in' ? has : !has;
    }
    const b = Number(expected);
    if (!Number.isFinite(a) || !Number.isFinite(b)) return false;
    switch (op) {
      case '==': return a === b;
      case '!=': return a !== b;
      case '>':  return a > b;
      case '>=': return a >= b;
      case '<':  return a < b;
      case '<=': return a <= b;
      default:   return a === b;
    }
  }
  const a = String(actual ?? '').trim().toLowerCase();
  const b = String(expected ?? '').trim().toLowerCase();
  switch (op) {
    case '==': return a === b;
    case '!=': return a !== b;
    case 'contains': return !!b && a.includes(b);
    case 'not_contains': return !b || !a.includes(b);
    case 'in': return b.split(',').map((s) => s.trim()).filter(Boolean).includes(a);
    case 'not_in': return !b.split(',').map((s) => s.trim()).filter(Boolean).includes(a);
    default: return a === b;
  }
}

function evaluateRule(rule, ctx) {
  const meta = FIELD_META[rule.field];
  if (!meta) return { passed: true, label: rule.field, actual: null, reason: '' };

  if (rule.field === 'hasItem') {
    const parts = String(rule.value ?? '').split(':');
    const itemId = Number(parts[0]);
    const minCount = Math.max(1, Number(parts[1]) || 1);
    const actualCount = ctx.itemCounts.get(itemId) || 0;
    const has = actualCount >= minCount;
    const passed = rule.op === '!=' ? !has : has;
    const label = `${meta.label} ${rule.op} ${itemId}${minCount > 1 ? ` (x${minCount})` : ''}`;
    return {
      passed,
      label,
      actual: actualCount,
      reason: passed ? '' : `${label} (mevcut: ${actualCount})`,
    };
  }

  if (rule.field === 'itemCount') {
    const itemId = Number(rule.param || 0);
    const actual = ctx.itemCounts.get(itemId) || 0;
    const passed = compareValues(actual, rule.op, rule.value, 'number');
    const label = `Eşya[${itemId}] adedi ${rule.op} ${rule.value}`;
    return {
      passed,
      label,
      actual,
      reason: passed ? '' : `${label} (mevcut: ${actual})`,
    };
  }

  const actual = ctx[rule.field];
  const passed = compareValues(actual, rule.op, rule.value, meta.type);
  const label = `${meta.label} ${rule.op} ${rule.value}`;
  return {
    passed,
    label,
    actual,
    reason: passed ? '' : `${label} (mevcut: ${actual})`,
  };
}

function evaluateCondition(rawGroup, ctx) {
  const group = normalizeGroup(rawGroup);
  if (!group.rules.length) {
    return { passed: true, logic: group.logic, reasons: [], details: [] };
  }

  const results = group.rules.map((item) => {
    if (Array.isArray(item.rules)) return evaluateCondition(item, ctx);
    return evaluateRule(item, ctx);
  });

  const passed = group.logic === 'OR'
    ? results.some((r) => r.passed)
    : results.every((r) => r.passed);

  const reasons = [];
  const details = [];
  for (const r of results) {
    if (Array.isArray(r.details)) {
      details.push(...r.details);
      if (!r.passed) reasons.push(...r.reasons);
    } else {
      details.push({ label: r.label, actual: r.actual, passed: r.passed });
      if (!r.passed && r.reason) reasons.push(r.reason);
    }
  }
  return {
    passed,
    logic: group.logic,
    reasons: passed ? [] : reasons,
    details,
  };
}

module.exports = {
  FIELD_META,
  VALID_OPS,
  buildContext,
  normalizeGroup,
  needsInventoryDetails,
  evaluateCondition,
  inferClassGroup,
};
