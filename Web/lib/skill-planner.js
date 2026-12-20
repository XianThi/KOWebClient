'use strict';

// Modüler Otomatik Skill Planlayıcı (1298/1299 ve USKO uyumlu):
// - Karakterin güncel classId, level ve skillPoints[0..8] bilgisine göre puanı yeten açık skilleri seçer.
// - Atak, DB (Debuff), Kendi Buffları ve Parti Heal/Buff/Cure kategorilerini destekler.
// - Aynı buffType slotunu paylaşan buff/debuff'larda yalnızca en yüksek kademeyi seçer (ör. en yüksek AC, en yüksek HP, en yüksek Resist, STR).
// - Heal seçiminde anlık heal'ları (healAmount > 0) Restore/HoT'lara (hotAmount > 0) göre önceliklendirir.
// - Hem canlı otomatik güncelleme (automation.js), hem şablon adımı (template-runner.js) için ortak kullanılır.

const GROUND_TARGETS = new Set([10, 11, 12, 16]);
const SELF_BUFF_TARGETS = new Set([1, 2, 3, 4, 6, 36]);
const PARTY_BUFF_TARGETS = new Set([2, 3, 4, 6, 36]);
const SINGLE_HEAL_TARGETS = new Set([2, 3]);
const GROUP_HEAL_TARGETS = new Set([6, 13, 15]);

function isUnlocked(skill, level, skillPoints) {
  if (!skill) return false;
  if (skill.tree >= 5 && skill.tree <= 8) {
    return Number(skillPoints?.[skill.tree] ?? 0) >= Number(skill.level || 0);
  }
  return Number(level || 0) >= Number(skill.level || 0);
}

function normalizeTrees(trees) {
  if (!trees) return [];
  const arr = Array.isArray(trees) ? trees : String(trees).split(/[,\s]+/);
  return [...new Set(arr.map((x) => Number(x)).filter((n) => Number.isInteger(n) && n >= 0 && n <= 8))];
}

function treeAllowed(skill, wantedTrees) {
  if (!wantedTrees.length) return true;
  return wantedTrees.includes(Number(skill.tree));
}

function sortStrongestFirst(a, b) {
  const aTree = a.tree >= 5 ? 1 : 0;
  const bTree = b.tree >= 5 ? 1 : 0;
  if (bTree !== aTree) return bTree - aTree;
  if ((b.level || 0) !== (a.level || 0)) return (b.level || 0) - (a.level || 0);
  if ((b.mp || 0) !== (a.mp || 0)) return (b.mp || 0) - (a.mp || 0);
  return (b.id || 0) - (a.id || 0);
}

// Aynı buffType (ör. HP=1, AC=2, Stat=7, Resist=8) slotundaki düşük kademeleri eler; sıralı listeden en güçlüsünü tutar.
function dedupeByBuffType(skills) {
  const seen = new Set();
  const out = [];
  for (const s of skills) {
    const bt = Number(s?.buffType || 0);
    if (bt > 0) {
      if (seen.has(bt)) continue;
      seen.add(bt);
    }
    out.push(s);
  }
  return out;
}

// Heal önceliği: anlık heal (healAmount > 0) her zaman HoT/Restore'un önündedir; kendi içinde yüksek iyileştirme kazanır.
function sortBestHeal(a, b) {
  const aInst = (a.healAmount || 0) > 0 ? 1 : 0;
  const bInst = (b.healAmount || 0) > 0 ? 1 : 0;
  if (bInst !== aInst) return bInst - aInst;
  if ((b.healAmount || 0) !== (a.healAmount || 0)) return (b.healAmount || 0) - (a.healAmount || 0);
  if ((b.hotAmount || 0) !== (a.hotAmount || 0)) return (b.hotAmount || 0) - (a.hotAmount || 0);
  return sortStrongestFirst(a, b);
}

function isHealSkill(s) {
  if (s.type !== 3) return false;
  const heal = Number(s.healAmount || 0);
  const hot = Number(s.hotAmount || 0);
  return heal > 0 || hot > 0 || (heal === 0 && hot === 0);
}

function selectAutoSkills(classSkills, world, opts = {}) {
  const level = Number(world?.level || 0);
  const skillPoints = Array.isArray(world?.skillPoints) ? world.skillPoints : [];
  const wantedTrees = normalizeTrees(opts.trees);
  const includeAoe = !!opts.includeAoe;
  const maxAttack = Math.max(1, Math.min(12, Number(opts.maxAttack ?? opts.maxCount ?? 4)));
  const maxDebuff = Math.max(1, Math.min(8, Number(opts.maxDebuff ?? 4)));
  const maxBuffs = Math.max(1, Math.min(8, Number(opts.maxBuffs ?? 6)));

  const unlocked = (Array.isArray(classSkills) ? classSkills : []).filter((s) => !s.emote && isUnlocked(s, level, skillPoints));

  // 1) Atak skilleri (tekli düşman hedefi veya opsiyonel AoE; saf debuff type===4 hariç)
  const attackPool = unlocked
    .filter((s) => treeAllowed(s, wantedTrees))
    .filter((s) => {
      if (s.type === 4) return false; // debuff'lar ayrı kategoride
      if (s.target === 7) return true;
      if (includeAoe && GROUND_TARGETS.has(s.target)) return true;
      return false;
    })
    .sort(sortStrongestFirst);
  const attackIds = attackPool.slice(0, maxAttack).map((s) => s.id);

  // 2) DB / Debuff skilleri (type === 4 ve düşman/alan hedefi; aynı buffType'ta en güçlüsü)
  const debuffPool = dedupeByBuffType(
    unlocked
      .filter((s) => treeAllowed(s, wantedTrees))
      .filter((s) => s.type === 4 && (s.target === 7 || GROUND_TARGETS.has(s.target)))
      .sort(sortStrongestFirst)
  );
  const debuffIds = debuffPool.slice(0, maxDebuff).map((s) => s.id);

  // 3) Kendi buff'ları (type === 4 ve kendine/dosta/partiye; aynı buffType'ta en güçlüsü)
  const selfBuffPool = dedupeByBuffType(
    unlocked
      .filter((s) => treeAllowed(s, wantedTrees))
      .filter((s) => s.type === 4 && SELF_BUFF_TARGETS.has(s.target))
      .sort(sortStrongestFirst)
  );
  const selfBuffIds = selfBuffPool.slice(0, maxBuffs).map((s) => s.id);

  // 4) Parti Heal / Grup Heal / Parti Buff / Cure
  const singleHeals = unlocked
    .filter((s) => isHealSkill(s) && SINGLE_HEAL_TARGETS.has(s.target))
    .sort(sortBestHeal);
  const groupHeals = unlocked
    .filter((s) => isHealSkill(s) && GROUP_HEAL_TARGETS.has(s.target))
    .sort(sortBestHeal);
  const partyBuffPool = dedupeByBuffType(
    unlocked
      .filter((s) => treeAllowed(s, wantedTrees))
      .filter((s) => s.type === 4 && PARTY_BUFF_TARGETS.has(s.target))
      .sort(sortStrongestFirst)
  );
  const hasCure = unlocked.some((s) => s.type === 5);

  return {
    attackIds,
    debuffIds,
    selfBuffIds,
    healSkill: singleHeals[0]?.id || 0,
    groupHealSkill: groupHeals[0]?.id || 0,
    partyBuffIds: partyBuffPool.slice(0, maxBuffs).map((s) => s.id),
    hasCure,
  };
}

function arraysEqual(a, b) {
  if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (Number(a[i]) !== Number(b[i])) return false;
  return true;
}

function mergeSkillIds(existing, incoming, mode, limit, buffTypeById = null) {
  const raw = mode === 'prepend' ? [...incoming, ...(existing || [])] : incoming;
  const out = [];
  const seenBuffTypes = new Set();
  for (const id of raw) {
    const n = Number(id);
    if (!(n > 0) || out.includes(n)) continue;
    if (buffTypeById) {
      const bt = Number(buffTypeById.get(n) || 0);
      if (bt > 0) {
        if (seenBuffTypes.has(bt)) continue;
        seenBuffTypes.add(bt);
      }
    }
    out.push(n);
    if (out.length >= limit) break;
  }
  return out;
}

function applyAutoSkills(settings, classSkills, world, opts = {}) {
  const picked = selectAutoSkills(classSkills, world, opts);
  const next = JSON.parse(JSON.stringify(settings));
  const mode = opts.mode === 'prepend' ? 'prepend' : 'replace';
  const maxAttack = Math.max(1, Math.min(12, Number(opts.maxAttack ?? opts.maxCount ?? 4)));
  const maxDebuff = Math.max(1, Math.min(8, Number(opts.maxDebuff ?? 4)));
  const buffTypeById = new Map((Array.isArray(classSkills) ? classSkills : []).map((s) => [Number(s.id), Number(s.buffType || 0)]));
  let changed = false;

  const doAttack = opts.attack !== false;
  const doDebuff = !!opts.debuff;
  const doBuffs = !!opts.buffs;
  const doParty = !!opts.party;

  if (doAttack && picked.attackIds.length) {
    const merged = mergeSkillIds(next.assistant.attack.skillIds, picked.attackIds, mode, maxAttack);
    if (!arraysEqual(next.assistant.attack.skillIds, merged)) {
      next.assistant.attack.skillIds = merged;
      changed = true;
    }
  }

  if (doDebuff && picked.debuffIds.length) {
    const merged = mergeSkillIds(next.assistant.attack.debuffSkillIds, picked.debuffIds, mode, maxDebuff, buffTypeById);
    if (!arraysEqual(next.assistant.attack.debuffSkillIds, merged)) {
      next.assistant.attack.debuffSkillIds = merged;
      changed = true;
    }
  }

  if (doBuffs && picked.selfBuffIds.length) {
    const existingIds = (next.assistant.buffs || []).map((b) => Number(b?.skillId ?? b));
    const mergedIds = mergeSkillIds(existingIds, picked.selfBuffIds, mode, 8, buffTypeById);
    if (!arraysEqual(existingIds, mergedIds)) {
      const byId = new Map((next.assistant.buffs || []).map((b) => [Number(b?.skillId ?? b), b]));
      next.assistant.buffs = mergedIds.map((id) => byId.get(id) || {
        skillId: id, enabled: true, mode: 'buff', threshold: 70, intervalSeconds: 60,
      });
      changed = true;
    }
  }

  if (doParty) {
    if (picked.healSkill && Number(next.assistant.party.healSkill) !== picked.healSkill) {
      next.assistant.party.healSkill = picked.healSkill;
      changed = true;
    }
    if (picked.groupHealSkill && Number(next.assistant.party.groupHealSkill) !== picked.groupHealSkill) {
      next.assistant.party.groupHealSkill = picked.groupHealSkill;
      changed = true;
    }
    if (picked.partyBuffIds.length) {
      const existingIds = (next.assistant.party.buffs || []).map((b) => Number(b?.skillId ?? b));
      const mergedIds = mergeSkillIds(existingIds, picked.partyBuffIds, mode, 8, buffTypeById);
      if (!arraysEqual(existingIds, mergedIds)) {
        next.assistant.party.buffs = mergedIds;
        changed = true;
      }
    }
    if (picked.hasCure && !next.assistant.party.cure) {
      next.assistant.party.cure = true;
      changed = true;
    }
  }

  return { changed, settings: next, picked };
}

module.exports = { selectAutoSkills, applyAutoSkills, isUnlocked, dedupeByBuffType };
