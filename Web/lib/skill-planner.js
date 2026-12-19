'use strict';

// Modüler Otomatik Skill Planlayıcı (1298/1299 ve USKO uyumlu):
// - Karakterin güncel classId, level ve skillPoints[0..8] bilgisine göre puanı yeten açık skilleri seçer.
// - Atak, DB (Debuff), Kendi Buffları ve Parti Heal/Buff/Cure kategorilerini destekler.
// - Hem canlı otomatik güncelleme (automation.js), hem şablon adımı (template-runner.js) için ortak kullanılır.

const GROUND_TARGETS = new Set([10, 11, 12, 16]);
const SELF_BUFF_TARGETS = new Set([1, 2, 6]);
const PARTY_BUFF_TARGETS = new Set([2, 3, 6]);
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

function selectAutoSkills(classSkills, world, opts = {}) {
  const level = Number(world?.level || 0);
  const skillPoints = Array.isArray(world?.skillPoints) ? world.skillPoints : [];
  const wantedTrees = normalizeTrees(opts.trees);
  const includeAoe = !!opts.includeAoe;
  const maxAttack = Math.max(1, Math.min(12, Number(opts.maxAttack ?? opts.maxCount ?? 4)));
  const maxDebuff = Math.max(1, Math.min(8, Number(opts.maxDebuff ?? 4)));
  const maxBuffs = Math.max(1, Math.min(8, Number(opts.maxBuffs ?? 4)));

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

  // 2) DB / Debuff skilleri (type === 4 ve düşman/alan hedefi)
  const debuffPool = unlocked
    .filter((s) => treeAllowed(s, wantedTrees))
    .filter((s) => s.type === 4 && (s.target === 7 || GROUND_TARGETS.has(s.target)))
    .sort(sortStrongestFirst);
  const debuffIds = debuffPool.slice(0, maxDebuff).map((s) => s.id);

  // 3) Kendi buff'ları (type === 4 ve kendine/dosta/partiye)
  const selfBuffPool = unlocked
    .filter((s) => treeAllowed(s, wantedTrees))
    .filter((s) => s.type === 4 && SELF_BUFF_TARGETS.has(s.target))
    .sort(sortStrongestFirst);
  const selfBuffIds = selfBuffPool.slice(0, maxBuffs).map((s) => s.id);

  // 4) Parti Heal / Grup Heal / Parti Buff / Cure
  const singleHeals = unlocked
    .filter((s) => s.type === 3 && SINGLE_HEAL_TARGETS.has(s.target))
    .sort(sortStrongestFirst);
  const groupHeals = unlocked
    .filter((s) => s.type === 3 && GROUP_HEAL_TARGETS.has(s.target))
    .sort(sortStrongestFirst);
  const partyBuffPool = unlocked
    .filter((s) => treeAllowed(s, wantedTrees))
    .filter((s) => s.type === 4 && PARTY_BUFF_TARGETS.has(s.target))
    .sort(sortStrongestFirst);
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

function mergeSkillIds(existing, incoming, mode, limit) {
  if (mode === 'prepend') {
    const out = [];
    for (const id of [...incoming, ...(existing || [])]) {
      const n = Number(id);
      if (n > 0 && !out.includes(n)) out.push(n);
      if (out.length >= limit) break;
    }
    return out;
  }
  return incoming.slice(0, limit);
}

function applyAutoSkills(settings, classSkills, world, opts = {}) {
  const picked = selectAutoSkills(classSkills, world, opts);
  const next = JSON.parse(JSON.stringify(settings));
  const mode = opts.mode === 'prepend' ? 'prepend' : 'replace';
  const maxAttack = Math.max(1, Math.min(12, Number(opts.maxAttack ?? opts.maxCount ?? 4)));
  const maxDebuff = Math.max(1, Math.min(8, Number(opts.maxDebuff ?? 4)));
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
    const merged = mergeSkillIds(next.assistant.attack.debuffSkillIds, picked.debuffIds, mode, maxDebuff);
    if (!arraysEqual(next.assistant.attack.debuffSkillIds, merged)) {
      next.assistant.attack.debuffSkillIds = merged;
      changed = true;
    }
  }

  if (doBuffs && picked.selfBuffIds.length) {
    const existingIds = (next.assistant.buffs || []).map((b) => Number(b.skillId));
    const mergedIds = mergeSkillIds(existingIds, picked.selfBuffIds, mode, 8);
    if (!arraysEqual(existingIds, mergedIds)) {
      const byId = new Map((next.assistant.buffs || []).map((b) => [Number(b.skillId), b]));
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
      const mergedIds = mergeSkillIds(existingIds, picked.partyBuffIds, mode, 8);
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

module.exports = { selectAutoSkills, applyAutoSkills, isUnlocked };
