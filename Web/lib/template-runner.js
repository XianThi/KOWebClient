'use strict';

// Dinamik Şablon Yürütme Motoru (TemplateRunner):
// - Şablon CRUD + doğrulama
// - Dry-Run uygunluk önizlemesi (profil + VE/VEYA önkoşulları)
// - Karakter başına tek aktif şablon kilidi + öncelikli kuyruk + önkoşul yeniden doğrulama (revalidate)
// - Şablon bazlı bot politikası (pause_resume | stop | keep)
// - Alt-şablon dallanması (branch: if/else -> thenTemplateId / elseTemplateId)
// - P2P takas (trade_give), pazar tarama/alım (market_buy_under), NPC/diyalog, gate/warp, dükkan, banka, hareket

const { buildContext, normalizeGroup, needsInventoryDetails, evaluateCondition } = require('./conditions');
const { memberKey } = require('./fleet');

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function posXZ(pos) {
  if (Array.isArray(pos) && pos.length >= 3) {
    const x = Number(pos[0]), z = Number(pos[2]);
    return Number.isFinite(x) && Number.isFinite(z) ? { x, z } : null;
  }
  if (Array.isArray(pos) && pos.length === 2) {
    const x = Number(pos[0]), z = Number(pos[1]);
    return Number.isFinite(x) && Number.isFinite(z) ? { x, z } : null;
  }
  if (pos && typeof pos === 'object') {
    const x = Number(pos.x), z = Number(pos.z);
    return Number.isFinite(x) && Number.isFinite(z) ? { x, z } : null;
  }
  return null;
}

const VALID_PROFILES = new Set(['any', 'ko_1298', 'usko_modern']);
const VALID_BOT_POLICIES = new Set(['pause_resume', 'stop', 'keep']);
const STEP_TYPES = new Set([
  'move', 'gate_warp', 'npc_talk', 'dialog_select', 'dialog_close',
  'shop_buy', 'shop_sell', 'shop_repair',
  'bank_deposit', 'bank_withdraw',
  'market_buy_under', 'trade_give',
  'use_item', 'stat_point', 'skill_point', 'auto_skills', 'anvil_upgrade',
  'town', 'sit', 'wait', 'assistant', 'party_join', 'branch',
]);

function normalizeStep(raw, index) {
  if (!raw || typeof raw !== 'object') return null;
  const type = String(raw.type || '').trim();
  if (!STEP_TYPES.has(type)) return null;
  const step = {
    id: String(raw.id || `step_${index + 1}`),
    type,
    label: String(raw.label || '').trim().slice(0, 80),
    params: raw.params && typeof raw.params === 'object' ? { ...raw.params } : {},
    onConditionFalse: raw.onConditionFalse === 'stop' ? 'stop' : 'skip',
    onFail: ['stop', 'skip', 'retry'].includes(raw.onFail) ? raw.onFail : 'stop',
    retries: Math.max(0, Math.min(5, Math.round(Number(raw.retries ?? 1)))),
    timeoutMs: Math.max(1000, Math.min(180000, Math.round(Number(raw.timeoutMs ?? 25000)))),
  };
  if (raw.condition && typeof raw.condition === 'object') {
    const cond = normalizeGroup(raw.condition);
    if (cond.rules.length) step.condition = cond;
  }
  return step;
}

function uniqueNames(existing, additions) {
  const seen = new Set();
  const out = [];
  for (const raw of [...(existing || []), ...(additions || [])]) {
    const s = String(raw || '').trim();
    if (!s) continue;
    const low = s.toLowerCase();
    if (seen.has(low)) continue;
    seen.add(low);
    out.push(s);
  }
  return out;
}

class TemplateRunner {
  constructor({ repo, hub, access, automation, fleet, tooltips = null }) {
    this.repo = repo;
    this.hub = hub;
    this.access = access;
    this.automation = automation;
    this.fleet = fleet;
    this.tooltips = tooltips;
    this.activeByChar = new Map(); // charKey -> { runId, cancelled, suspendedForRecovery }
    this.charStages = new Map();   // charKey -> lastStage
    this.rejoinTimers = new Map(); // groupId -> timeout handle (debounced party rejoin)
    this.localAccount = Object.freeze({ id: null, username: 'Yerel', role: 'admin', planId: null, maxPlayers: null, expiresAt: null, disabled: false });

    this.hub.statusHooks?.push((managerName, status) => this.onStatus(managerName, status));
    this.recoveryTimer = setInterval(() => {
      this.tickRecovery().catch(() => {});
    }, 1000);
    this.recoveryTimer.unref?.();
    this.initRecovery();
  }

  close() {
    if (this.recoveryTimer) clearInterval(this.recoveryTimer);
    this.recoveryTimer = null;
    for (const t of this.rejoinTimers.values()) clearTimeout(t);
    this.rejoinTimers.clear();
  }

  // ------------------------------------------------------------------ 60 sn Yeniden Başlatma Kurtarma & Partiye Dönüş

  recoveryTimeoutMsFor(manager, player, groupId = '') {
    const g = groupId
      ? this.repo.findGroup(groupId)
      : this.repo.groups().find((grp) => (grp.members || []).some((m) => m.manager === manager && m.player === player));
    const sec = Math.max(5, Math.min(600, Number(g?.policy?.recoveryTimeoutSec) || 60));
    return sec * 1000;
  }

  initRecovery() {
    const now = Date.now();
    const pending = this.repo.taskRuns().filter(
      (r) => r.status === 'running' || r.status === 'queued' || r.status === 'awaiting_recovery',
    );
    if (!pending.length) return;
    for (const r of pending) {
      const deadline = now + this.recoveryTimeoutMsFor(r.manager, r.player, r.groupId);
      this.repo.updateTaskRun(r.id, {
        status: 'awaiting_recovery',
        recoveryDeadlineAt: deadline,
      }).catch(() => {});
    }
    console.log(`[template] Sunucu yeniden başladı: ${pending.length} yarım/bekleyen görev kurtarma onayı bekliyor.`);
  }

  onStatus(managerName, status) {
    const players = status?.players || [];
    for (const p of players) {
      const key = memberKey(managerName, p.name);
      const prevStage = this.charStages.get(key);
      this.charStages.set(key, p.stage);

      // Karakter oyundayken koptu/relog'a düştü: çalışan ve kuyruktaki görevleri kurtarmaya al
      if (prevStage === 'InGame' && p.stage !== 'InGame') {
        const active = this.activeByChar.get(key);
        if (active) {
          active.suspendedForRecovery = true;
          active.cancelled = true;
        }
        const affected = this.repo.taskRuns().filter(
          (r) => r.manager === managerName && r.player === p.name && (r.status === 'running' || r.status === 'queued'),
        );
        for (const r of affected) {
          this.repo.updateTaskRun(r.id, {
            status: 'awaiting_recovery',
            recoveryDeadlineAt: null, // karakter oyuna dönünce geri sayım başlar
            error: 'Karakter bağlantısı koptu — oyuna dönünce kurtarma onayı beklenecek',
          }).then((upd) => this.broadcastRun(upd)).catch(() => {});
        }
      }

      // Karakter tekrar oyuna döndü: bekleyen recovery görevleri için 60 sn geri sayım başlat
      if (prevStage !== 'InGame' && p.stage === 'InGame') {
        const waiting = this.repo.taskRuns().filter(
          (r) => r.manager === managerName && r.player === p.name && r.status === 'awaiting_recovery' && !r.recoveryDeadlineAt,
        );
        if (waiting.length) {
          const now = Date.now();
          for (const r of waiting) {
            const deadline = now + this.recoveryTimeoutMsFor(r.manager, r.player, r.groupId);
            this.repo.updateTaskRun(r.id, {
              recoveryDeadlineAt: deadline,
              error: 'Yeniden bağlandı — devam veya iptal talimatı bekleniyor',
            }).then((upd) => this.broadcastRun(upd)).catch(() => {});
          }
          this.broadcastRecovery();
        }
      }
    }
  }

  recoverySnapshot() {
    const now = Date.now();
    const list = this.repo.taskRuns()
      .filter((r) => r.status === 'awaiting_recovery')
      .sort((a, b) => (a.recoveryDeadlineAt || Infinity) - (b.recoveryDeadlineAt || Infinity) || (a.createdAt || 0) - (b.createdAt || 0))
      .map((r) => {
        const grp = r.groupId
          ? this.repo.findGroup(r.groupId)
          : this.repo.groups().find((g) => (g.members || []).some((m) => m.manager === r.manager && m.player === r.player));
        const tpl = this.repo.findTemplate(r.templateId);
        return {
          ...r,
          totalSteps: tpl?.steps?.length || 0,
          groupName: grp?.name || '',
          autoRejoinOnRestart: grp ? grp.policy?.autoRejoinOnRestart !== false : false,
          remainingSec: r.recoveryDeadlineAt ? Math.max(0, Math.ceil((r.recoveryDeadlineAt - now) / 1000)) : null,
        };
      });
    return { count: list.length, runs: list };
  }

  broadcastRecovery() {
    try {
      this.hub.broadcast?.({ type: 'recovery.updated', ...this.recoverySnapshot() });
    } catch { /* ignore */ }
  }

  schedulePartyRejoin(manager, player, groupId = '') {
    const group = groupId
      ? this.repo.findGroup(groupId)
      : this.repo.groups().find((g) => (g.members || []).some((m) => m.manager === manager && m.player === player));
    if (!group || group.policy?.autoRejoinOnRestart === false) return;
    if (this.rejoinTimers.has(group.id)) return;
    const handle = setTimeout(() => {
      this.rejoinTimers.delete(group.id);
      this.fleet.setupParty(this.localAccount, group.id, { invite: true, startBot: true })
        .then((res) => {
          console.log(`[recovery] "${group.name}" partisine otomatik dönüş uygulandı (${res.okCount}/${res.total})`);
          this.hub.broadcast?.({ type: 'recovery.rejoined', groupId: group.id, groupName: group.name, okCount: res.okCount, total: res.total });
        })
        .catch((err) => console.warn(`[recovery] "${group.name}" otomatik parti dönüşü başarısız: ${err.message}`));
    }, 1200);
    handle.unref?.();
    this.rejoinTimers.set(group.id, handle);
  }

  async tickRecovery() {
    const now = Date.now();
    const expired = this.repo.taskRuns().filter(
      (r) => r.status === 'awaiting_recovery' && r.recoveryDeadlineAt && now >= r.recoveryDeadlineAt,
    );
    if (!expired.length) return;
    for (const r of expired) {
      const upd = await this.repo.updateTaskRun(r.id, {
        status: 'cancelled',
        recoveryDeadlineAt: null,
        error: 'Kurtarma süresi doldu — otomatik iptal edildi (parti politikasına dönülüyor)',
        finishedAt: now,
      });
      this.broadcastRun(upd);
      this.schedulePartyRejoin(r.manager, r.player, r.groupId);
    }
    this.broadcastRecovery();
  }

  async decideRecovery({ action, runId = '', all = false, rejoinParty = true } = {}) {
    if (action !== 'resume' && action !== 'cancel') throw new Error('Geçersiz kurtarma kararı (resume | cancel)');
    const waiting = this.repo.taskRuns().filter((r) => r.status === 'awaiting_recovery');
    const targets = all ? waiting : waiting.filter((r) => r.id === runId);
    if (!targets.length) return { ok: true, affected: 0 };

    const charsToPump = new Set();
    for (const r of targets) {
      if (action === 'resume') {
        const upd = await this.repo.updateTaskRun(r.id, {
          status: 'queued',
          recoveryDeadlineAt: null,
          error: '',
        });
        this.broadcastRun(upd);
        charsToPump.add(memberKey(r.manager, r.player));
      } else {
        const upd = await this.repo.updateTaskRun(r.id, {
          status: 'cancelled',
          recoveryDeadlineAt: null,
          error: 'Kurtarma ekranında kullanıcı tarafından iptal edildi',
          finishedAt: Date.now(),
        });
        this.broadcastRun(upd);
        if (rejoinParty) this.schedulePartyRejoin(r.manager, r.player, r.groupId);
      }
    }
    for (const key of charsToPump) this.pumpCharQueue(key, this.localAccount);
    this.broadcastRecovery();
    return { ok: true, action, affected: targets.length };
  }

  // ------------------------------------------------------------------ Şablon CRUD

  normalizeTemplatePayload(body, existing = null) {
    const name = String(body.name ?? existing?.name ?? '').trim();
    if (!name || name.length > 80) throw new Error('Şablon adı 1-80 karakter olmalı');
    const dup = this.repo.findTemplateByName(name);
    if (dup && dup.id !== existing?.id) throw new Error(`Bu isimde şablon zaten var: ${name}`);
    const description = body.description !== undefined ? String(body.description || '').slice(0, 300) : (existing?.description || '');
    const profileRaw = body.profile ?? existing?.profile ?? 'any';
    const profile = VALID_PROFILES.has(profileRaw) ? profileRaw : 'any';
    const bpRaw = body.botPolicy ?? existing?.botPolicy ?? 'pause_resume';
    const botPolicy = VALID_BOT_POLICIES.has(bpRaw) ? bpRaw : 'pause_resume';
    const priority = Math.max(1, Math.min(100, Math.round(Number(body.priority ?? existing?.priority ?? 50))));
    const preconditions = body.preconditions !== undefined
      ? normalizeGroup(body.preconditions)
      : normalizeGroup(existing?.preconditions);
    const rawSteps = body.steps !== undefined ? body.steps : (existing?.steps || []);
    if (!Array.isArray(rawSteps)) throw new Error('Adımlar liste (array) olmalı');
    const steps = rawSteps.map(normalizeStep).filter(Boolean).slice(0, 120);
    return { name, description, profile, botPolicy, priority, preconditions, steps };
  }

  listTemplates() {
    return this.repo.templates().sort((a, b) => a.name.localeCompare(b.name, 'tr'));
  }

  getTemplate(id) {
    const t = this.repo.findTemplate(id);
    if (!t) throw new Error('Şablon bulunamadı');
    return t;
  }

  async createTemplate(body) {
    const data = this.normalizeTemplatePayload(body);
    return this.repo.createTemplate(data);
  }

  async updateTemplate(id, body) {
    const existing = this.getTemplate(id);
    const data = this.normalizeTemplatePayload(body, existing);
    return this.repo.updateTemplate(id, data);
  }

  async duplicateTemplate(id) {
    const src = this.getTemplate(id);
    let copyName = `${src.name} (Kopya)`;
    let n = 2;
    while (this.repo.findTemplateByName(copyName)) {
      copyName = `${src.name} (Kopya ${n++})`;
    }
    return this.repo.createTemplate({
      name: copyName,
      description: src.description,
      profile: src.profile,
      botPolicy: src.botPolicy,
      priority: src.priority,
      preconditions: structuredClone(src.preconditions || {}),
      steps: structuredClone(src.steps || []),
    });
  }

  async deleteTemplate(id) {
    this.getTemplate(id);
    await this.repo.deleteTemplate(id);
    return { ok: true };
  }

  // ------------------------------------------------------------------ Canlı oyuncu & detay yardımcıları

  livePlayer(managerName, playerName) {
    const manager = this.hub.managers.get(managerName);
    if (!manager?.online) return { managerOnline: false, player: null };
    const player = (manager.status?.players || []).find((p) => p.name === playerName) || null;
    return { managerOnline: true, player };
  }

  findLiveCharacterByName(characterName) {
    const wanted = String(characterName || '').trim().toLowerCase();
    if (!wanted) return null;
    for (const manager of this.hub.managers.values()) {
      if (!manager.online) continue;
      for (const p of manager.status?.players || []) {
        const cn = String(p.info?.characterName || '').trim().toLowerCase();
        if (cn === wanted && p.stage === 'InGame') {
          return { manager: manager.name, player: p.name, data: p };
        }
      }
    }
    return null;
  }

  async fetchDetails(managerName, playerName) {
    try {
      const r = await this.hub.sendCommand(managerName, 'player.details', { name: playerName });
      if (r?.ok && r.data) return r.data;
    } catch { /* ignore */ }
    return null;
  }

  async evaluateTarget(template, target, { fetchInv = true } = {}) {
    const { manager, player } = target;
    const live = this.livePlayer(manager, player);
    const characterName = live.player?.info?.characterName || target.characterName || player;
    if (!live.managerOnline) {
      return { manager, player, characterName, eligible: false, stage: 'Offline', reasons: ['Manager çevrimdışı'], details: [] };
    }
    if (!live.player || live.player.stage !== 'InGame') {
      const stage = live.player?.stage || 'Offline';
      return { manager, player, characterName, eligible: false, stage, reasons: [`Karakter oyunda değil (${stage})`], details: [] };
    }
    const profileActual = (live.player.world?.isKo1298 || live.player.world?.navigation?.profile === 'ko_1298') ? 'ko_1298' : 'usko_modern';
    if (template.profile && template.profile !== 'any' && template.profile !== profileActual) {
      return {
        manager, player, characterName, eligible: false, stage: 'InGame',
        reasons: [`Profil uyumsuz (şablon: ${template.profile}, karakter: ${profileActual})`],
        details: [{ label: `Profil == ${template.profile}`, actual: profileActual, passed: false }],
      };
    }
    let details = null;
    if (fetchInv && needsInventoryDetails(template.preconditions)) {
      details = await this.fetchDetails(manager, player);
    }
    const ctx = buildContext(live.player, { details, member: target });
    const evalRes = evaluateCondition(template.preconditions, ctx);
    return {
      manager,
      player,
      characterName,
      eligible: evalRes.passed,
      stage: 'InGame',
      level: ctx.level,
      zone: ctx.zone,
      zoneName: ctx.zoneName,
      className: ctx.class,
      gold: ctx.gold,
      reasons: evalRes.reasons,
      details: evalRes.details,
    };
  }

  async dryRun(templateId, { groupId, targets } = {}) {
    const template = this.getTemplate(templateId);
    const list = this.fleet.resolveTargets({ groupId, targets });
    const results = [];
    for (const t of list) {
      results.push(await this.evaluateTarget(template, t, { fetchInv: true }));
    }
    const eligibleCount = results.filter((r) => r.eligible).length;
    return {
      templateId: template.id,
      templateName: template.name,
      total: results.length,
      eligibleCount,
      ineligibleCount: results.length - eligibleCount,
      results,
    };
  }

  // ------------------------------------------------------------------ Çalışma listesi & başlatma / iptal

  listRuns({ activeOnly = false, limit = 80 } = {}) {
    let list = this.repo.taskRuns();
    if (activeOnly) {
      list = list.filter((r) => r.status === 'running' || r.status === 'queued' || r.status === 'awaiting_recovery');
    }
    return list
      .sort((a, b) => (b.createdAt || 0) - (a.createdAt || 0))
      .slice(0, limit);
  }

  broadcastRun(run) {
    if (!run) return;
    try {
      this.hub.broadcast?.({ type: 'template.run', run });
    } catch { /* ignore */ }
  }

  async enqueue(account, templateId, { groupId = '', targets, staggerMs, priority, source = 'manual' } = {}) {
    const template = this.getTemplate(templateId);
    const list = this.fleet.resolveTargets({ groupId, targets });
    if (!list.length) throw new Error('Hedef karakter yok');
    const group = groupId ? this.repo.findGroup(groupId) : null;
    const delay = Math.max(0, Math.min(10000, Number(staggerMs ?? group?.policy?.staggerMs ?? 500)));
    const prio = Math.max(1, Math.min(100, Math.round(Number(priority ?? template.priority ?? 50))));

    const runs = [];
    for (let i = 0; i < list.length; i++) {
      const t = list[i];
      const live = this.livePlayer(t.manager, t.player);
      const characterName = live.player?.info?.characterName || t.characterName || t.player;
      const run = await this.repo.createTaskRun({
        templateId: template.id,
        templateName: template.name,
        groupId: groupId || '',
        manager: t.manager,
        player: t.player,
        characterName,
        status: 'queued',
        priority: prio,
        stepIndex: 0,
        completedSteps: [],
        botWasRunning: false,
        source,
        error: '',
        recoveryDeadlineAt: null,
        startedAt: null,
        finishedAt: null,
      });
      runs.push(run);
      this.broadcastRun(run);
    }

    // Her karakterin kuyruğunu kademeli (staggerMs) başlat
    runs.forEach((run, idx) => {
      const key = memberKey(run.manager, run.player);
      const startDelay = idx * delay;
      if (startDelay > 0) {
        setTimeout(() => this.pumpCharQueue(key, account || this.localAccount), startDelay).unref();
      } else {
        this.pumpCharQueue(key, account || this.localAccount);
      }
    });

    return { templateId: template.id, templateName: template.name, queued: runs.length, runs };
  }

  async cancelRun(runId) {
    const run = this.repo.findTaskRun(runId);
    if (!run) throw new Error('Çalışma kaydı bulunamadı');
    const key = memberKey(run.manager, run.player);
    const active = this.activeByChar.get(key);
    if (active && active.runId === run.id) {
      active.cancelled = true;
    }
    if (run.status === 'queued' || run.status === 'awaiting_recovery') {
      const upd = await this.repo.updateTaskRun(run.id, {
        status: 'cancelled',
        error: 'Kullanıcı tarafından iptal edildi',
        finishedAt: Date.now(),
      });
      this.broadcastRun(upd);
      return upd;
    }
    return run;
  }

  async cancelAllForChar(manager, player) {
    const key = memberKey(manager, player);
    const active = this.activeByChar.get(key);
    if (active) active.cancelled = true;
    const runs = this.repo.taskRuns().filter(
      (r) => r.manager === manager && r.player === player && (r.status === 'queued' || r.status === 'running' || r.status === 'awaiting_recovery'),
    );
    for (const r of runs) {
      if (r.status !== 'running') {
        const upd = await this.repo.updateTaskRun(r.id, { status: 'cancelled', error: 'İptal edildi', finishedAt: Date.now() });
        this.broadcastRun(upd);
      }
    }
    return { ok: true, count: runs.length };
  }

  // ------------------------------------------------------------------ Karakter başına tek aktif yürütücü

  pumpCharQueue(charKey, account) {
    if (this.activeByChar.has(charKey)) return;
    const [manager, player] = charKey.split('\n');
    const awaiting = this.repo.taskRuns().some((r) => r.manager === manager && r.player === player && r.status === 'awaiting_recovery');
    if (awaiting) return;
    const next = this.repo.taskRuns()
      .filter((r) => r.manager === manager && r.player === player && r.status === 'queued')
      .sort((a, b) => (b.priority - a.priority) || ((a.createdAt || 0) - (b.createdAt || 0)))[0];
    if (!next) return;

    const token = { runId: next.id, cancelled: false };
    this.activeByChar.set(charKey, token);
    this.executeRun(next, token, account || this.localAccount)
      .catch((err) => console.error(`[template] run ${next.id} beklenmeyen hata:`, err))
      .finally(() => {
        this.activeByChar.delete(charKey);
        this.pumpCharQueue(charKey, account || this.localAccount);
      });
  }

  async executeRun(run, token, account) {
    const template = this.repo.findTemplate(run.templateId);
    if (!template) {
      const upd = await this.repo.updateTaskRun(run.id, { status: 'failed', error: 'Şablon silinmiş', finishedAt: Date.now() });
      this.broadcastRun(upd);
      return;
    }

    // Çalıştırma öncesi önkoşul yeniden doğrulama (revalidate)
    const target = { manager: run.manager, player: run.player, characterName: run.characterName };
    const check = await this.evaluateTarget(template, target, { fetchInv: true });
    if (!check.eligible) {
      const upd = await this.repo.updateTaskRun(run.id, {
        status: 'skipped',
        error: `Önkoşul sağlanmadı: ${check.reasons.join('; ')}`,
        finishedAt: Date.now(),
      });
      this.broadcastRun(upd);
      return;
    }

    const liveStart = this.livePlayer(run.manager, run.player);
    const botWasRunning = !!liveStart.player?.world?.assistant?.running;
    let current = await this.repo.updateTaskRun(run.id, {
      status: 'running',
      botWasRunning,
      startedAt: run.startedAt || Date.now(),
      error: '',
    });
    this.broadcastRun(current);

    let botStoppedByUs = false;
    try {
      if (botWasRunning && (template.botPolicy === 'pause_resume' || template.botPolicy === 'stop')) {
        await this.doAction(account, run.manager, run.player, 'assistant.stop', {});
        botStoppedByUs = true;
      }

      const completed = Array.isArray(current.completedSteps) ? [...current.completedSteps] : [];
      const startIndex = Math.max(0, Number(current.stepIndex || 0));
      await this.runSteps(template.steps || [], {
        run: current,
        token,
        account,
        startIndex,
        completed,
        depth: 0,
      });

      if (token.suspendedForRecovery) {
        return;
      }
      if (token.cancelled) {
        current = await this.repo.updateTaskRun(run.id, {
          status: 'cancelled',
          completedSteps: completed,
          error: 'Kullanıcı tarafından iptal edildi',
          finishedAt: Date.now(),
        });
      } else {
        current = await this.repo.updateTaskRun(run.id, {
          status: 'done',
          stepIndex: (template.steps || []).length,
          completedSteps: completed,
          finishedAt: Date.now(),
        });
      }
      this.broadcastRun(current);
    } catch (err) {
      if (token.suspendedForRecovery) return;
      const status = token.cancelled ? 'cancelled' : 'failed';
      current = await this.repo.updateTaskRun(run.id, {
        status,
        error: err.message || 'Adım hatası',
        finishedAt: Date.now(),
      });
      this.broadcastRun(current);
    } finally {
      if (botStoppedByUs && template.botPolicy === 'pause_resume') {
        const liveEnd = this.livePlayer(run.manager, run.player);
        if (liveEnd.managerOnline && liveEnd.player?.stage === 'InGame' && !liveEnd.player?.world?.dead) {
          await this.doAction(account, run.manager, run.player, 'assistant.start', {}).catch(() => {});
        }
      }
    }
  }

  async runSteps(steps, ctx) {
    const { run, token, account, startIndex, completed, depth } = ctx;
    for (let i = startIndex; i < steps.length; i++) {
      if (token.cancelled) return;
      const step = steps[i];
      if (depth === 0) {
        const upd = await this.repo.updateTaskRun(run.id, { stepIndex: i, completedSteps: completed });
        this.broadcastRun(upd);
      }

      // Adım içi koşul kontrolü
      if (step.condition && step.condition.rules?.length) {
        const live = this.livePlayer(run.manager, run.player);
        if (!live.player || live.player.stage !== 'InGame') throw new Error('Karakter oyunda değil');
        const details = needsInventoryDetails(step.condition) ? await this.fetchDetails(run.manager, run.player) : null;
        const evalRes = evaluateCondition(step.condition, buildContext(live.player, { details }));
        if (!evalRes.passed) {
          completed.push({ index: i, type: step.type, label: step.label || step.type, status: 'skipped', note: evalRes.reasons.join('; '), at: Date.now() });
          if (step.onConditionFalse === 'stop') {
            throw new Error(`Adım ${i + 1} koşulu sağlanmadı: ${evalRes.reasons.join('; ')}`);
          }
          continue;
        }
      }

      const maxAttempts = step.onFail === 'retry' ? (1 + (step.retries || 1)) : 1;
      let lastErr = null;
      let ok = false;
      for (let attempt = 1; attempt <= maxAttempts; attempt++) {
        if (token.cancelled) return;
        try {
          await this.executeStep(step, { run, token, account, completed, depth });
          ok = true;
          break;
        } catch (err) {
          lastErr = err;
          if (attempt < maxAttempts) await this.cancellableSleep(1000, token);
        }
      }

      if (ok) {
        completed.push({ index: i, type: step.type, label: step.label || step.type, status: 'done', at: Date.now() });
      } else if (step.onFail === 'skip') {
        completed.push({ index: i, type: step.type, label: step.label || step.type, status: 'skipped', note: lastErr?.message || 'Hata atlandı', at: Date.now() });
      } else {
        throw new Error(`Adım ${i + 1} (${step.label || step.type}): ${lastErr?.message || 'Başarısız'}`);
      }
    }
  }

  async cancellableSleep(ms, token) {
    const end = Date.now() + Math.max(0, ms);
    while (Date.now() < end) {
      if (token.cancelled) return;
      await sleep(Math.min(200, end - Date.now()));
    }
  }

  async waitUntil(predicate, timeoutMs, token, intervalMs = 250) {
    const end = Date.now() + timeoutMs;
    while (Date.now() < end) {
      if (token.cancelled) return false;
      const val = await predicate();
      if (val) return val;
      await sleep(intervalMs);
    }
    return false;
  }

  async doAction(account, manager, player, action, args = {}) {
    const r = await this.access.execute(account, manager, 'player.action', { name: player, action, args });
    if (!r.ok) throw new Error(r.error || `${action} başarısız`);
    return r.data;
  }

  async fetchWorld(manager, player) {
    try {
      const r = await this.hub.sendCommand(manager, 'player.world', { name: player });
      if (r && r.ok && r.data) return r.data;
    } catch { /* yoksay */ }
    return this.livePlayer(manager, player).player?.world || null;
  }

  // ------------------------------------------------------------------ Adım yürütücüleri

  async executeStep(step, ctx) {
    const { run, token, account, completed, depth } = ctx;
    const p = step.params || {};
    const { manager, player } = run;
    const timeout = step.timeoutMs || 25000;

    switch (step.type) {
      case 'wait':
        await this.cancellableSleep(Math.min(180000, Math.max(100, Number(p.ms) || 1000)), token);
        return;

      case 'town':
        await this.doAction(account, manager, player, 'player.town', {});
        await this.cancellableSleep(2500, token);
        return;

      case 'sit':
        await this.doAction(account, manager, player, 'player.sit', { sit: p.sit !== false });
        return;

      case 'assistant':
        await this.doAction(account, manager, player, p.mode === 'stop' ? 'assistant.stop' : 'assistant.start', {});
        return;

      case 'use_item':
        await this.doAction(account, manager, player, 'item.use', { id: Number(p.itemId) });
        return;

      case 'stat_point':
        await this.doAction(account, manager, player, 'stat.add', { type: Number(p.type || 1), count: Math.max(1, Number(p.count) || 1) });
        return;

      case 'skill_point':
        await this.doAction(account, manager, player, 'skill.addPoint', { tree: Number(p.tree || 5), count: Math.max(1, Number(p.count) || 1) });
        return;

      case 'auto_skills': {
        const live = this.livePlayer(manager, player).player;
        if (!live || live.stage !== 'InGame') throw new Error('Karakter oyunda değil');
        await this.automation.syncAutoSkills(manager, live, {
          attack: p.attack !== false,
          debuff: !!p.debuff,
          buffs: !!p.buffs,
          party: !!p.party,
          trees: p.trees || '',
          includeAoe: !!p.includeAoe,
          maxAttack: Math.max(1, Math.min(12, Number(p.maxAttack) || 4)),
          mode: p.mode === 'prepend' ? 'prepend' : 'replace',
        });
        return;
      }

      case 'move': {
        const x = Number(p.x);
        const z = Number(p.z);
        if (!Number.isFinite(x) || !Number.isFinite(z)) throw new Error('Geçersiz X/Z koordinatı');
        const tol = Math.max(1, Number(p.tolerance) || 3);
        const startLive = this.livePlayer(manager, player);
        if (p.zone && startLive.player?.world?.zone != null && Number(startLive.player.world.zone) !== Number(p.zone)) {
          throw new Error(`Beklenen bölge ${p.zone}, mevcut bölge ${startLive.player.world.zone}`);
        }
        const startPos = posXZ(startLive.player?.world?.position);
        const estDist = startPos ? Math.hypot(startPos.x - x, startPos.z - z) : 0;
        const moveTimeout = Math.min(180000, Math.max(timeout, Math.ceil((estDist / 4.2) * 1000) + 12000));
        await this.doAction(account, manager, player, 'move.to', { x, z });
        const arrived = await this.waitUntil(() => {
          const cur = posXZ(this.livePlayer(manager, player).player?.world?.position);
          if (!cur) return false;
          return Math.hypot(cur.x - x, cur.z - z) <= tol;
        }, moveTimeout, token, 300);
        if (!arrived && !token.cancelled) throw new Error(`Hedefe ulaşılamadı (${x}, ${z})`);
        return;
      }

      case 'gate_warp': {
        const startZone = this.livePlayer(manager, player).player?.world?.zone;
        const args = {};
        if (p.gateId) args.id = Number(p.gateId);
        if (p.warpId) args.warpId = Number(p.warpId);
        if (p.warpName) args.warpName = String(p.warpName);
        await this.doAction(account, manager, player, 'gate.go', args);
        if (p.warpId || p.warpName || p.expectedZone) {
          const ok = await this.waitUntil(() => {
            const z = this.livePlayer(manager, player).player?.world?.zone;
            if (p.expectedZone) return Number(z) === Number(p.expectedZone);
            return z != null && z !== startZone;
          }, timeout, token, 400);
          if (!ok && !token.cancelled) throw new Error('Gate ışınlanması zaman aşımına uğradı');
        }
        return;
      }

      case 'npc_talk': {
        let npc = await this.resolveNearbyNpc(manager, player, p);
        // Çevrede henüz görünmüyorsa ve opsiyonel yakın X/Z verildiyse önce oraya yürü
        if (!npc && p.nearX !== undefined && p.nearZ !== undefined && p.nearX !== '' && p.nearZ !== ''
          && Number.isFinite(Number(p.nearX)) && Number.isFinite(Number(p.nearZ))) {
          const nearX = Number(p.nearX);
          const nearZ = Number(p.nearZ);
          const cur = posXZ(this.livePlayer(manager, player).player?.world?.position);
          if (!cur || Math.hypot(cur.x - nearX, cur.z - nearZ) > 10) {
            await this.executeStep({ type: 'move', params: { x: nearX, z: nearZ, tolerance: 8 }, timeoutMs: timeout }, ctx);
          }
          // Bölge NPC paketinin (WIZ_NPC_REGION / WIZ_REQ_NPCIN) gelmesi için 3 kez tara
          for (let attempt = 0; attempt < 4 && !npc && !token.cancelled; attempt++) {
            await this.cancellableSleep(attempt === 0 ? 700 : 800, token);
            npc = await this.resolveNearbyNpc(manager, player, p);
          }
        }
        if (!npc) throw new Error(`Yakında uygun NPC bulunamadı (SSID:${p.npcSsid || '-'} / ${p.npcName || '-'})`);
        // NPC bulunduysa tam konumuna yaklaş (5 m içine)
        const npcPos = posXZ(npc.position || npc.pos || npc);
        const curPos = posXZ(this.livePlayer(manager, player).player?.world?.position);
        if (npcPos && (!curPos || Math.hypot(curPos.x - npcPos.x, curPos.z - npcPos.z) > 5)) {
          await this.executeStep({ type: 'move', params: { x: npcPos.x, z: npcPos.z, tolerance: 4 }, timeoutMs: timeout }, ctx);
          await this.cancellableSleep(300, token);
        }
        await this.doAction(account, manager, player, 'npc.talk', { id: npc.id });
        const opened = await this.waitUntil(async () => {
          const w = await this.fetchWorld(manager, player);
          const d = w?.dialog;
          return !!(d && d.open);
        }, Math.min(timeout, 15000), token, 400);
        if (!opened && !token.cancelled) throw new Error('NPC diyaloğu açılmadı');
        return;
      }

      case 'dialog_select': {
        const d = await this.waitUntil(async () => {
          const w = await this.fetchWorld(manager, player);
          const dlg = w?.dialog;
          return dlg && dlg.open ? dlg : false;
        }, Math.min(timeout, 8000), token, 350);
        if (!d) throw new Error('Açık NPC diyaloğu yok');
        const options = Array.isArray(d.options) ? d.options : [];
        let chosenIndex = -1;
        if (p.menuId !== undefined && p.menuId !== '' && Number(p.menuId) > 0) {
          const found = options.find((o) => Number(o.menuId) === Number(p.menuId));
          if (found) chosenIndex = Number(found.index);
        }
        if (chosenIndex < 0 && p.textContains) {
          const q = String(p.textContains).trim().toLowerCase();
          const found = options.find((o) => String(o.text || '').toLowerCase().includes(q));
          if (found) chosenIndex = Number(found.index);
        }
        if (chosenIndex < 0 && p.fallbackIndex !== undefined && p.fallbackIndex !== '') {
          chosenIndex = Number(p.fallbackIndex);
        }
        if (chosenIndex < 0) throw new Error('Diyalogda eşleşen seçenek bulunamadı');
        await this.doAction(account, manager, player, 'dialog.select', { index: chosenIndex });
        await this.cancellableSleep(450, token);
        return;
      }

      case 'dialog_close':
        await this.doAction(account, manager, player, 'dialog.close', {});
        return;

      case 'shop_buy': {
        if (p.npcSsid || p.npcName || p.npcId) {
          const npc = await this.resolveNearbyNpc(manager, player, p);
          if (!npc) throw new Error('Dükkan NPC bulunamadı');
          await this.doAction(account, manager, player, 'shop.open', { npcId: npc.id });
          await this.cancellableSleep(1200, token);
        }
        await this.doAction(account, manager, player, 'shop.buy', { itemId: Number(p.itemId), count: Math.max(1, Number(p.count) || 1) });
        await this.cancellableSleep(400, token);
        return;
      }

      case 'shop_sell': {
        if (p.npcSsid || p.npcName || p.npcId) {
          const npc = await this.resolveNearbyNpc(manager, player, p);
          if (!npc) throw new Error('Dükkan NPC bulunamadı');
          await this.doAction(account, manager, player, 'shop.open', { npcId: npc.id });
          await this.cancellableSleep(1200, token);
        }
        if (p.slot !== undefined && p.slot !== '') {
          await this.doAction(account, manager, player, 'shop.sell', { slot: Number(p.slot), count: Number(p.count) || 1 });
        } else if (p.itemId) {
          const details = await this.fetchDetails(manager, player);
          const slots = (details?.inventory || []).filter((it) => Number(it.id) === Number(p.itemId));
          if (!slots.length) throw new Error(`Satılacak eşya envanterde yok: ${p.itemId}`);
          for (const it of slots) {
            await this.doAction(account, manager, player, 'shop.sell', { slot: it.index, count: Number(p.count) || it.count || 1 });
            await this.cancellableSleep(350, token);
          }
        }
        return;
      }

      case 'shop_repair': {
        if (p.npcSsid || p.npcName || p.npcId) {
          const npc = await this.resolveNearbyNpc(manager, player, p);
          if (!npc) throw new Error('Tamir NPC bulunamadı');
          await this.doAction(account, manager, player, 'shop.open', { npcId: npc.id });
          await this.cancellableSleep(1200, token);
        }
        await this.doAction(account, manager, player, 'shop.repair', { all: p.all !== false, includeInventory: !!p.includeInventory });
        await this.cancellableSleep(600, token);
        return;
      }

      case 'bank_deposit':
      case 'bank_withdraw': {
        const isDeposit = step.type === 'bank_deposit';
        if (p.npcSsid || p.npcName || p.npcId) {
          const npc = await this.resolveNearbyNpc(manager, player, p);
          if (!npc) throw new Error('Banka NPC bulunamadı');
          await this.doAction(account, manager, player, 'bank.open', { npcId: npc.id });
          await this.cancellableSleep(1500, token);
        }
        if (Number(p.coins) > 0) {
          await this.doAction(account, manager, player, 'bank.coins', { mode: isDeposit ? 'deposit' : 'withdraw', amount: Number(p.coins) });
          await this.cancellableSleep(400, token);
        }
        if (Number(p.itemId) > 0) {
          const details = await this.fetchDetails(manager, player);
          const list = isDeposit ? (details?.inventory || []) : (details?.bank || []);
          const matches = list.filter((it) => Number(it.id) === Number(p.itemId));
          if (!matches.length) throw new Error(`Eşya bulunamadı: ${p.itemId}`);
          let remaining = Number(p.count) > 0 ? Number(p.count) : Infinity;
          for (const it of matches) {
            if (remaining <= 0) break;
            const take = Math.min(remaining, Math.max(1, Number(it.count) || 1));
            if (isDeposit) {
              await this.doAction(account, manager, player, 'bank.deposit', { slot: it.index, count: take });
            } else {
              await this.doAction(account, manager, player, 'bank.withdraw', { bankSlot: it.index, count: take });
            }
            remaining -= take;
            await this.cancellableSleep(400, token);
          }
        }
        return;
      }

      case 'market_buy_under':
        await this.stepMarketBuyUnder(p, ctx);
        return;

      case 'trade_give':
        await this.stepTradeGive(p, ctx);
        return;

      case 'anvil_upgrade': {
        const parseSlots = (val) => {
          if (Array.isArray(val)) return val.map((x) => Number(x)).filter((n) => Number.isInteger(n) && n >= 0 && n < 28);
          return String(val || '').split(/[,\s]+/).map((x) => Number(x)).filter((n) => Number.isInteger(n) && n >= 0 && n < 28);
        };
        const itemSlots = parseSlots(p.itemSlots);
        const materialSlots = parseSlots(p.materialSlots);
        const args = {
          npcId: Number(p.npcId) || 0,
          itemSlots,
          materialSlots,
          repeat: Math.max(1, Math.min(20, Number(p.repeat) || 1)),
          isAccessory: !!p.isAccessory,
        };
        await this.doAction(account, manager, player, 'upgrade.start', args);
        const deadline = Date.now() + Math.max(15000, Number(step.timeoutMs) || 120000);
        while (Date.now() < deadline) {
          await this.cancellableSleep(1000, token);
          const live = this.livePlayer(manager, player);
          if (!live?.player?.world?.upgrade?.active) break;
        }
        return;
      }

      case 'party_join': {
        const gid = p.groupId || run.groupId;
        const group = gid
          ? this.repo.findGroup(gid)
          : this.repo.groups().find((g) => (g.members || []).some((m) => m.manager === manager && m.player === player));
        if (!group) throw new Error('Karakterin ait olduğu parti grubu bulunamadı');
        await this.fleet.setupParty(account, group.id, { invite: true, startBot: !!p.startBot });
        return;
      }

      case 'branch': {
        if (depth >= 4) throw new Error('Alt şablon dallanma derinliği aşıldı (en fazla 4)');
        const live = this.livePlayer(manager, player);
        const branchCond = normalizeGroup(p.condition);
        const details = needsInventoryDetails(branchCond) ? await this.fetchDetails(manager, player) : null;
        const evalRes = evaluateCondition(branchCond, buildContext(live.player, { details }));
        const targetTplId = evalRes.passed ? p.thenTemplateId : p.elseTemplateId;
        if (!targetTplId) return;
        const subTpl = this.repo.findTemplate(targetTplId);
        if (!subTpl) throw new Error(`Dallanma alt şablonu bulunamadı: ${targetTplId}`);
        await this.runSteps(subTpl.steps || [], {
          run,
          token,
          account,
          startIndex: 0,
          completed,
          depth: depth + 1,
        });
        return;
      }

      default:
        throw new Error(`Desteklenmeyen adım tipi: ${step.type}`);
    }
  }

  async resolveNearbyNpc(manager, player, params) {
    const world = await this.fetchWorld(manager, player);
    const npcs = Array.isArray(world?.npcList)
      ? world.npcList
      : (Array.isArray(world?.npcs) ? world.npcs : []);
    const pos = posXZ(world?.position) || { x: 0, z: 0 };
    if (params.npcId) {
      const exact = npcs.find((n) => Number(n.id) === Number(params.npcId));
      if (exact) return exact;
    }
    let candidates = npcs.filter((n) => !n.dead);
    if (params.npcSsid) {
      candidates = candidates.filter((n) => Number(n.ssid) === Number(params.npcSsid));
    } else if (params.npcName) {
      const q = String(params.npcName).trim().toLowerCase();
      candidates = candidates.filter((n) => String(n.name || '').toLowerCase().includes(q));
    }
    if (!candidates.length) return null;
    candidates.sort((a, b) => {
      const pa = posXZ(a.position || a.pos || a) || { x: 0, z: 0 };
      const pb = posXZ(b.position || b.pos || b) || { x: 0, z: 0 };
      return Math.hypot(pa.x - pos.x, pa.z - pos.z) - Math.hypot(pb.x - pos.x, pb.z - pos.z);
    });
    return candidates[0];
  }

  async stepMarketBuyUnder(p, { run, token, account }) {
    const { manager, player } = run;
    const itemId = Number(p.itemId);
    const maxPrice = Number(p.maxPrice);
    const maxCount = Math.max(1, Number(p.maxCount) || 1);
    const minGoldReserve = Math.max(0, Number(p.minGoldReserve) || 0);
    const scanMode = p.scanMode === 'all' ? 'all' : 'vitrine';
    if (!itemId || !maxPrice) throw new Error('market_buy_under için itemId ve maxPrice gerekli');

    const live = this.livePlayer(manager, player).player;
    const merchants = (live?.world?.merchants || []).filter((m) => !m.buying);
    const candidates = scanMode === 'vitrine'
      ? merchants.filter((m) => Array.isArray(m.vitrine) && m.vitrine.some((v) => Number(v) === itemId))
      : merchants;
    if (!candidates.length) throw new Error(`Çevrede eşleşen pazar bulunamadı (ItemID: ${itemId})`);

    let boughtTotal = 0;
    for (const m of candidates) {
      if (token.cancelled || boughtTotal >= maxCount) break;
      await this.doAction(account, manager, player, 'merchant.visit', { id: m.id });
      const opened = await this.waitUntil(() => {
        const w = this.livePlayer(manager, player).player?.world;
        return w?.merchant?.visitingId === m.id && Array.isArray(w.merchant.visitItems) && w.merchant.visitItems.length > 0
          ? w.merchant.visitItems
          : false;
      }, 12000, token, 300);
      if (!opened) continue;

      for (const slot of opened) {
        if (token.cancelled || boughtTotal >= maxCount) break;
        if (Number(slot.itemId) !== itemId) continue;
        const price = Number(slot.price || 0);
        if (price <= 0 || price > maxPrice) continue;
        const gold = Number(this.livePlayer(manager, player).player?.info?.gold || 0);
        const affordable = Math.floor((gold - minGoldReserve) / price);
        if (affordable <= 0) continue;
        const want = Math.min(maxCount - boughtTotal, Math.max(1, Number(slot.count) || 1), affordable);
        if (want <= 0) continue;
        await this.doAction(account, manager, player, 'merchant.buy', { slot: slot.slot, count: want });
        boughtTotal += want;
        await this.cancellableSleep(600, token);
      }
      await this.doAction(account, manager, player, 'merchant.leave', {}).catch(() => {});
      await this.cancellableSleep(300, token);
    }
    if (boughtTotal <= 0) throw new Error(`Uygun fiyatta/bütçede eşya alınamadı (ItemID: ${itemId}, <= ${maxPrice} Noah)`);
  }

  async stepTradeGive(p, { run, token, account }) {
    const { manager, player } = run;
    const targetName = String(p.targetCharacter || '').trim();
    if (!targetName) throw new Error('trade_give için hedef karakter adı (targetCharacter) gerekli');

    const giverLive = this.livePlayer(manager, player).player;
    const giverName = giverLive?.info?.characterName || run.characterName || player;

    // 1) Alıcı da bizim yönettiğimiz bir karakterse (farklı Manager dahil), trade oto-kabul listesine vereni ekle
    const managedReceiver = this.findLiveCharacterByName(targetName);
    if (managedReceiver) {
      const recId = this.fleet.identityOf(managedReceiver.data);
      if (recId) {
        const s = this.automation.settingsFor(recId.serverName, recId.characterName);
        s.requests.trade.autoAccept = true;
        s.requests.trade.allowedNames = uniqueNames(s.requests.trade.allowedNames, [giverName]);
        const saved = await this.automation.save(recId, account?.id || null, s);
        await this.automation.pushSection(managedReceiver.manager, managedReceiver.player, saved, 'requests');
      }
    }

    // 2) Çevredeki hedef oyuncuyu bul ve 4.5m içine yaklaş
    const findUser = () => {
      const users = this.livePlayer(manager, player).player?.world?.users || [];
      return users.find((u) => String(u.name || '').toLowerCase() === targetName.toLowerCase()) || null;
    };
    const user = findUser();
    if (!user) throw new Error(`Alıcı oyuncu çevrede görünmüyor: ${targetName}`);
    const curPos = this.livePlayer(manager, player).player?.world?.position;
    if (curPos) {
      const ux = user.x ?? user.pos?.x ?? curPos.x;
      const uz = user.z ?? user.pos?.z ?? curPos.z;
      if (Math.hypot(ux - curPos.x, uz - curPos.z) > 4.2) {
        await this.doAction(account, manager, player, 'move.to', { x: ux, z: uz });
        const close = await this.waitUntil(() => {
          const u = findUser();
          const mp = this.livePlayer(manager, player).player?.world?.position;
          if (!u || !mp) return false;
          return Math.hypot((u.x ?? u.pos?.x ?? 0) - mp.x, (u.z ?? u.pos?.z ?? 0) - mp.z) <= 4.5;
        }, 18000, token, 300);
        if (!close) throw new Error(`${targetName} yanına yaklaşılamadı`);
      }
    }

    // 3) Takas isteği gönder ve açılmasını bekle
    await this.doAction(account, manager, player, 'trade.request', { name: targetName });
    const opened = await this.waitUntil(() => {
      const ph = this.livePlayer(manager, player).player?.world?.trade?.phase;
      if (ph === 'open') return 'open';
      if (ph === 'cancelled' || ph === 'failed') return ph;
      return false;
    }, 15000, token, 250);
    if (opened !== 'open') throw new Error(`Takas penceresi açılmadı (${opened || 'zaman aşımı'})`);

    try {
      // 4) Eşyaları ve/veya Noah'ı ekle
      const itemEntries = [];
      if (Array.isArray(p.items)) {
        for (const it of p.items) {
          if (it && Number(it.itemId) > 0) itemEntries.push({ itemId: Number(it.itemId), count: Number(it.count) || 0 });
        }
      }
      if (Number(p.itemId) > 0) {
        itemEntries.push({ itemId: Number(p.itemId), count: Number(p.count) || 0 });
      }
      if (itemEntries.length) {
        const details = await this.fetchDetails(manager, player);
        const inv = details?.inventory || [];
        const usedSlots = new Set();
        for (const req of itemEntries) {
          const slot = inv.find((s) => Number(s.id) === req.itemId && !usedSlots.has(s.index));
          if (!slot) throw new Error(`Takas edilecek eşya envanterde yok: ${req.itemId}`);
          usedSlots.add(slot.index);
          const args = { slot: slot.index };
          if (req.count > 0) args.count = req.count;
          await this.doAction(account, manager, player, 'trade.add', args);
          await this.cancellableSleep(350, token);
        }
      }
      if (Number(p.coins) > 0) {
        await this.doAction(account, manager, player, 'trade.add', { coins: Number(p.coins) });
        await this.cancellableSleep(350, token);
      }

      // 5) Onayla (decide) ve tamamlanmasını bekle
      await this.doAction(account, manager, player, 'trade.decide', {});
      const done = await this.waitUntil(() => {
        const ph = this.livePlayer(manager, player).player?.world?.trade?.phase;
        if (ph === 'done' || ph === 'cancelled' || ph === 'failed') return ph;
        return false;
      }, 20000, token, 250);
      if (done !== 'done') {
        const reason = this.livePlayer(manager, player).player?.world?.trade?.lastResult || done || 'zaman aşımı';
        throw new Error(`Takas tamamlanamadı: ${reason}`);
      }
    } catch (err) {
      await this.doAction(account, manager, player, 'trade.cancel', {}).catch(() => {});
      throw err;
    }
  }
}

module.exports = { TemplateRunner, STEP_TYPES, VALID_PROFILES, VALID_BOT_POLICIES };
