'use strict';

// Modüler Stat & Skill Puan Dağıtım Şablonları (1298/1299 ve USKO uyumlu):
// - Stat şablonları ve Skill şablonları birbirinden bağımsız seçilebilir (karıştırılıp kullanılabilir).
// - Sıralı hedef (cap) adımlarını takip eder: her adım hedefe ulaştığında sonraki adıma geçer.
// - Skill dağıtımında KO kurallarına uyar: ağaç başına max = karakter seviyesi, Usta (8) yalnızca Lv60+ (max = level - 59).

const STAT_NAMES = { 1: 'STR', 2: 'HP', 3: 'DEX', 4: 'INT', 5: 'MP' };
const STAT_BY_ALIAS = {
  str: 1, strength: 1, '1': 1,
  hp: 2, sta: 2, stamina: 2, '2': 2,
  dex: 3, dexterity: 3, '3': 3,
  int: 4, intel: 4, intelligence: 4, '4': 4,
  mp: 5, cha: 5, magic: 5, '5': 5,
};

function jobGroupOf(classId) {
  const base = Number(classId || 0) % 100;
  if ([1, 5, 6].includes(base)) return 'warrior';
  if ([2, 7, 8].includes(base)) return 'rogue';
  if ([3, 9, 10].includes(base)) return 'mage';
  if ([4, 11, 12].includes(base)) return 'priest';
  return 'any';
}

// 1. job açılmış mı? (classId % 100: 1..4 başlangıç, 5/7/9/11 1. job, 6/8/10/12 Master)
function isJobChanged(classId, level) {
  const base = Number(classId || 0) % 100;
  return Number(level || 0) >= 10 && base >= 5 && base <= 12;
}

// Master (8. ağaç) açılmış mı? (yalnızca 6/8/10/12 Master sınıfları ve Lv60+)
function isMasterUnlocked(classId, level) {
  const base = Number(classId || 0) % 100;
  return Number(level || 0) >= 60 && [6, 8, 10, 12].includes(base);
}

const STAT_TEMPLATES = [
  // Warrior
  {
    id: 'warrior_str_hp', job: 'warrior', name: 'Warrior: Full STR → HP',
    desc: 'STR 255 olana kadar verir, kalan tüm puanları HP\'ye aktarır (Atak / Farm).',
    steps: [{ stat: 1, to: 255 }, { stat: 2, to: 255 }],
  },
  {
    id: 'warrior_balanced', job: 'warrior', name: 'Warrior: Dengeli (STR 140 → HP 120 → STR 255 → HP)',
    desc: 'Erken seviyelerde dayanıklılık için STR ve HP\'yi dengeli yükseltir.',
    steps: [{ stat: 1, to: 140 }, { stat: 2, to: 120 }, { stat: 1, to: 255 }, { stat: 2, to: 255 }],
  },
  {
    id: 'warrior_tank', job: 'warrior', name: 'Warrior: Tank (STR 100 → HP 255 → STR)',
    desc: 'Silah/zırh için STR 100, ardından Full HP (Tank).',
    steps: [{ stat: 1, to: 100 }, { stat: 2, to: 255 }, { stat: 1, to: 255 }],
  },
  // Rogue
  {
    id: 'rogue_dex_hp', job: 'rogue', name: 'Rogue: Full DEX → HP',
    desc: 'DEX 255 olana kadar verir, kalan puanları HP\'ye aktarır (Okçu / Suikast standart).',
    steps: [{ stat: 3, to: 255 }, { stat: 2, to: 255 }],
  },
  {
    id: 'rogue_safe_farm', job: 'rogue', name: 'Rogue: Farm Dengeli (DEX 170 → HP 120 → DEX 255 → HP)',
    desc: 'Slotlarda ölmemek için DEX 170 sonrası HP 120 yapar, sonra Full DEX devam eder.',
    steps: [{ stat: 3, to: 170 }, { stat: 2, to: 120 }, { stat: 3, to: 255 }, { stat: 2, to: 255 }],
  },
  // Mage
  {
    id: 'mage_paper_mp', job: 'mage', name: 'Mage: Paper / MP (INT 110 → MP 255 → HP)',
    desc: 'INT 110 (Linen/Paper), ardından Full MP 255, kalanı HP.',
    steps: [{ stat: 4, to: 110 }, { stat: 5, to: 255 }, { stat: 2, to: 255 }],
  },
  {
    id: 'mage_chitin_mp', job: 'mage', name: 'Mage: Chitin / INT (INT 160 → MP 255 → HP)',
    desc: 'Chitin zırhlar için INT 160, ardından Full MP 255, kalanı HP.',
    steps: [{ stat: 4, to: 160 }, { stat: 5, to: 255 }, { stat: 2, to: 255 }],
  },
  {
    id: 'mage_hp_mp', job: 'mage', name: 'Mage: Dayanıklı (INT 110 → HP 160 → MP 255 → HP)',
    desc: 'AoE farm için önce HP 160, sonra Full MP 255.',
    steps: [{ stat: 4, to: 110 }, { stat: 2, to: 160 }, { stat: 5, to: 255 }, { stat: 2, to: 255 }],
  },
  // Priest
  {
    id: 'priest_int_hp', job: 'priest', name: 'Priest: INT / Chitin (INT 188 → HP 255 → STR)',
    desc: 'Chitin/Shell destek Priest: INT 188, kalanı Full HP.',
    steps: [{ stat: 4, to: 188 }, { stat: 2, to: 255 }, { stat: 1, to: 255 }],
  },
  {
    id: 'priest_low_int', job: 'priest', name: 'Priest: Düşük INT (INT 110 → HP 255 → STR)',
    desc: 'Full Plate / düşük INT destek Priest: INT 110, kalanı Full HP.',
    steps: [{ stat: 4, to: 110 }, { stat: 2, to: 255 }, { stat: 1, to: 255 }],
  },
  {
    id: 'priest_bp_str', job: 'priest', name: 'Priest: Battle Priest / STR (STR 255 → HP 150 → INT)',
    desc: 'STR Battle Priest (BP) farm için: Full STR 255, ardından HP.',
    steps: [{ stat: 1, to: 255 }, { stat: 2, to: 150 }, { stat: 4, to: 255 }],
  },
];

const SKILL_TEMPLATES = [
  // Warrior (5: Saldırı, 6: Savunma, 7: Berserker, 8: Usta)
  {
    id: 'warrior_attack_def', job: 'warrior', name: 'Warrior: Saldırı + Savunma',
    desc: 'Saldırı 60 → Savunma 45 → Usta 20 → Saldırı 80',
    steps: [{ tree: 5, to: 60 }, { tree: 6, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'warrior_berserker', job: 'warrior', name: 'Warrior: Berserker + Saldırı',
    desc: 'Berserker 60 → Saldırı 45 → Usta 20 → Berserker 80',
    steps: [{ tree: 7, to: 60 }, { tree: 5, to: 45 }, { tree: 8, to: 20 }, { tree: 7, to: 80 }],
  },
  {
    id: 'warrior_tank_def', job: 'warrior', name: 'Warrior: Tank (Savunma + Saldırı)',
    desc: 'Savunma 60 → Saldırı 45 → Usta 20 → Savunma 80',
    steps: [{ tree: 6, to: 60 }, { tree: 5, to: 45 }, { tree: 8, to: 20 }, { tree: 6, to: 80 }],
  },
  // Rogue (5: Okçuluk, 6: Suikast, 7: Keşif, 8: Usta)
  {
    id: 'rogue_archery', job: 'rogue', name: 'Rogue: Okçu (Okçuluk + Keşif)',
    desc: 'Okçuluk 60 → Keşif 45 → Usta 20 → Okçuluk 80',
    steps: [{ tree: 5, to: 60 }, { tree: 7, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'rogue_assassin', job: 'rogue', name: 'Rogue: Suikast (Suikast + Keşif)',
    desc: 'Suikast 60 → Keşif 45 → Usta 20 → Suikast 80',
    steps: [{ tree: 6, to: 60 }, { tree: 7, to: 45 }, { tree: 8, to: 20 }, { tree: 6, to: 80 }],
  },
  // Mage (5: Ateş, 6: Buz, 7: Şimşek, 8: Usta)
  {
    id: 'mage_fire_ice', job: 'mage', name: 'Mage: Ateş + Buz (FR / GR)',
    desc: 'Ateş 60 → Buz 45 → Usta 20 → Ateş 80',
    steps: [{ tree: 5, to: 60 }, { tree: 6, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'mage_fire_lr', job: 'mage', name: 'Mage: Ateş + Şimşek (FR / LR)',
    desc: 'Ateş 60 → Şimşek 45 → Usta 20 → Ateş 80',
    steps: [{ tree: 5, to: 60 }, { tree: 7, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'mage_ice_lr', job: 'mage', name: 'Mage: Buz + Şimşek (GR / LR)',
    desc: 'Buz 60 → Şimşek 45 → Usta 20 → Buz 80',
    steps: [{ tree: 6, to: 60 }, { tree: 7, to: 45 }, { tree: 8, to: 20 }, { tree: 6, to: 80 }],
  },
  {
    id: 'mage_lr_ice', job: 'mage', name: 'Mage: Şimşek + Buz (LR / GR)',
    desc: 'Şimşek 60 → Buz 45 → Usta 20 → Şimşek 80',
    steps: [{ tree: 7, to: 60 }, { tree: 6, to: 45 }, { tree: 8, to: 20 }, { tree: 7, to: 80 }],
  },
  // Priest (5: İyileştirme, 6: Kutsama/Buff, 7: Lanet/DB, 8: Usta)
  {
    id: 'priest_buff_heal', job: 'priest', name: 'Priest: Buff + Heal (Kutsama + İyileştirme)',
    desc: 'Kutsama 60 → İyileştirme 45 → Usta 20 → Kutsama 80',
    steps: [{ tree: 6, to: 60 }, { tree: 5, to: 45 }, { tree: 8, to: 20 }, { tree: 6, to: 80 }],
  },
  {
    id: 'priest_heal_buff', job: 'priest', name: 'Priest: Heal + Buff (İyileştirme + Kutsama)',
    desc: 'İyileştirme 60 → Kutsama 45 → Usta 20 → İyileştirme 80',
    steps: [{ tree: 5, to: 60 }, { tree: 6, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'priest_db_heal', job: 'priest', name: 'Priest: DB + Heal (Lanet + İyileştirme)',
    desc: 'Lanet 60 → İyileştirme 45 → Usta 20 → Lanet 80',
    steps: [{ tree: 7, to: 60 }, { tree: 5, to: 45 }, { tree: 8, to: 20 }, { tree: 7, to: 80 }],
  },
  {
    id: 'priest_heal_db', job: 'priest', name: 'Priest: Heal + DB (İyileştirme + Lanet)',
    desc: 'İyileştirme 60 → Lanet 45 → Usta 20 → İyileştirme 80',
    steps: [{ tree: 5, to: 60 }, { tree: 7, to: 45 }, { tree: 8, to: 20 }, { tree: 5, to: 80 }],
  },
  {
    id: 'priest_bp_buff', job: 'priest', name: 'Priest: Battle Priest (Kutsama + İyileştirme + Lanet)',
    desc: 'Kutsama 54 → İyileştirme 45 → Lanet 30 → Usta 20',
    steps: [{ tree: 6, to: 54 }, { tree: 5, to: 45 }, { tree: 7, to: 30 }, { tree: 8, to: 20 }],
  },
];

// Özel stat metni ayrıştırıcı: "STR:255, HP:160" veya "1:255, 2:160"
function parseCustomStatSteps(text) {
  const steps = [];
  for (const part of String(text || '').split(/[,;\n]+/)) {
    const m = /^\s*([a-zA-Z0-9]+)\s*[:= ]\s*(\d+)\s*$/.exec(part);
    if (!m) continue;
    const stat = STAT_BY_ALIAS[m[1].toLowerCase()];
    const to = Math.max(1, Math.min(255, Number(m[2])));
    if (stat && to > 0) steps.push({ stat, to });
  }
  return steps;
}

// Özel skill metni ayrıştırıcı: "6:60, 5:45, 8:20"
function parseCustomSkillSteps(text) {
  const steps = [];
  for (const part of String(text || '').split(/[,;\n]+/)) {
    const m = /^\s*(\d+)\s*[:= ]\s*(\d+)\s*$/.exec(part);
    if (!m) continue;
    const tree = Number(m[1]);
    const to = Math.max(1, Math.min(83, Number(m[2])));
    if (tree >= 5 && tree <= 8 && to > 0) steps.push({ tree, to });
  }
  return steps;
}

function resolveStatSteps(templateId, customText) {
  if (!templateId) return [];
  if (templateId === 'custom') return parseCustomStatSteps(customText);
  return STAT_TEMPLATES.find((t) => t.id === templateId)?.steps || [];
}

function resolveSkillSteps(templateId, customText) {
  if (!templateId) return [];
  if (templateId === 'custom') return parseCustomSkillSteps(customText);
  return SKILL_TEMPLATES.find((t) => t.id === templateId)?.steps || [];
}

// Dağıtılacak stat planını hesaplar: [{ type: 1..5, count }]
function planStatAllocation(world, templateId, customText) {
  const pt = world?.points;
  let free = Number(pt?.stat || 0);
  if (free <= 0 || !Array.isArray(pt?.stats) || pt.stats.length < 5) return [];
  const steps = resolveStatSteps(templateId, customText);
  if (!steps.length) return [];

  const cur = pt.stats.slice(0, 5).map((n) => Number(n || 0));
  const totals = new Map();

  for (const step of steps) {
    if (free <= 0) break;
    const idx = step.stat - 1;
    if (idx < 0 || idx > 4) continue;
    const cap = Math.min(255, Number(step.to || 0));
    const need = cap - cur[idx];
    if (need <= 0) continue;
    const add = Math.min(free, need);
    cur[idx] += add;
    free -= add;
    totals.set(step.stat, (totals.get(step.stat) || 0) + add);
  }

  return [...totals.entries()].map(([type, count]) => ({ type, count, name: STAT_NAMES[type] }));
}

// Dağıtılacak skill planını hesaplar: [{ tree: 5..8, count }]
function planSkillAllocation(world, templateId, customText) {
  const pt = world?.points;
  let free = Number(pt?.skill || 0);
  if (free <= 0 || !Array.isArray(pt?.trees) || pt.trees.length < 4) return [];
  const level = Number(world?.level || 0);
  if (!isJobChanged(world?.classId, level)) return [];
  const masterOk = isMasterUnlocked(world?.classId, level);
  const steps = resolveSkillSteps(templateId, customText);
  if (!steps.length) return [];

  const cur = pt.trees.slice(0, 4).map((n) => Number(n || 0));
  const totals = new Map();

  for (const step of steps) {
    if (free <= 0) break;
    const idx = step.tree - 5;
    if (idx < 0 || idx > 3) continue;
    // KO kuralı: normal ağaçlar (5-7) <= karakter seviyesi; Usta (8) yalnızca Master görevi bitmiş (6/8/10/12) ve Lv60+ (<= level - 59)
    if (step.tree === 8 && !masterOk) continue;
    const maxAllowed = step.tree === 8 ? Math.max(0, level - 59) : level;
    const cap = Math.min(maxAllowed, Number(step.to || 0));
    const need = cap - cur[idx];
    if (need <= 0) continue;
    const add = Math.min(free, need);
    cur[idx] += add;
    free -= add;
    totals.set(step.tree, (totals.get(step.tree) || 0) + add);
  }

  return [...totals.entries()].map(([tree, count]) => ({ tree, count }));
}

module.exports = {
  STAT_NAMES,
  STAT_TEMPLATES,
  SKILL_TEMPLATES,
  jobGroupOf,
  parseCustomStatSteps,
  parseCustomSkillSteps,
  planStatAllocation,
  planSkillAllocation,
};
