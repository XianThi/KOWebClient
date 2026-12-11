'use strict';

// Arka Plan Olay Tetikleyicileri (TriggerWatcher — Faz 5.3):
// - Envanter diff / drop (item_gained), pazar vitrin eşleşmesi (market_match),
//   seviye artışı (level_reached), envanter boş yer eşiği (inv_low),
//   bölgeye giriş (zone_entered) ve periyodik (periodic) tetikleyicileri izler.
// - Eşleşme olduğunda VE/VEYA koşul motorundan geçirir, cooldown kontrol eder ve
//   TemplateRunner öncelikli kuyruğuna ekler.

const { buildContext, normalizeGroup, needsInventoryDetails, evaluateCondition } = require('./conditions');
const { memberKey } = require('./fleet');

const VALID_SCOPE_TYPES = new Set(['all', 'group', 'characters']);
const VALID_EVENT_TYPES = new Set(['item_gained', 'market_match', 'level_reached', 'inv_low', 'zone_entered', 'periodic', 'boss_spotted']);

const EVENT_TYPE_META = {
  item_gained:   { label: 'Eşya Düştü / Kazanıldı (Drop)', hint: 'Envanterdeki belirli bir eşyanın adedi arttığında tetiklenir (boşsa herhangi yeni eşya).' },
  market_match:  { label: 'Pazar Vitrini Eşleşmesi', hint: 'Çevredeki bir satış pazarının vitrininde aranan ItemID göründüğünde tetiklenir.' },
  level_reached: { label: 'Seviye Artışı / Hedef Level', hint: 'Karakter seviye atladığında veya belirlenen seviyeye ulaştığında tetiklenir.' },
  inv_low:       { label: 'Envanter Boş Yer Azaldı', hint: 'Envanter boş yuva sayısı belirlenen eşiğin altına düştüğünde tetiklenir.' },
  zone_entered:  { label: 'Bölgeye Giriş (Zone)', hint: 'Karakter belirtilen bölgeye (örn: 21 Moradon) geçtiğinde tetiklenir.' },
  periodic:      { label: 'Periyodik Zamanlayıcı', hint: 'Karakter oyundayken belirlenen aralıkla (saniye) çalışır.' },
  boss_spotted:  { label: 'Boss Görüldü (Radar)', hint: 'Karakterin görüş alanında canlı bir boss belirdiğinde tetiklenir (ad boşsa tüm bosslar).' },
};

function cleanEventConfig(type, raw) {
  const c = raw && typeof raw === 'object' ? raw : {};
  switch (type) {
    case 'item_gained':
      return {
        itemId: Number(c.itemId) > 0 ? Number(c.itemId) : 0,
        minDelta: Math.max(1, Math.round(Number(c.minDelta) || 1)),
      };
    case 'market_match':
      return {
        itemId: Number(c.itemId) > 0 ? Number(c.itemId) : 0,
      };
    case 'level_reached':
      return {
        minLevel: Math.max(1, Math.min(100, Math.round(Number(c.minLevel) || 1))),
      };
    case 'inv_low':
      return {
        maxInvFree: Math.max(0, Math.min(28, Math.round(Number(c.maxInvFree ?? 3)))),
      };
    case 'zone_entered':
      return {
        zone: c.zone !== undefined && c.zone !== '' ? Number(c.zone) : null,
      };
    case 'periodic':
      return {
        intervalSec: Math.max(15, Math.min(86400, Math.round(Number(c.intervalSec) || 300))),
      };
    case 'boss_spotted':
      return {
        bossName: String(c.bossName || '').trim().slice(0, 64),
      };
    default:
      return {};
  }
}

function cleanTargets(list) {
  if (!Array.isArray(list)) return [];
  const seen = new Set();
  const out = [];
  for (const t of list) {
    if (!t || typeof t !== 'object') continue;
    const manager = String(t.manager || '').trim();
    const player = String(t.player || '').trim();
    if (!manager || !player) continue;
    const k = memberKey(manager, player);
    if (seen.has(k)) continue;
    seen.add(k);
    out.push({ manager, player, characterName: String(t.characterName || '').trim() });
  }
  return out;
}

class TriggerWatcher {
  constructor({ repo, hub, templates, fleet }) {
    this.repo = repo;
    this.hub = hub;
    this.templates = templates;
    this.fleet = fleet;
    this.charSnap = new Map();     // charKey -> { level, zone, invFree, itemCounts: Map|null, stage }
    this.cooldowns = new Map();    // `${triggerId}\n${charKey}` -> lastFireMs
    this.invPolling = false;
    this.localAccount = Object.freeze({ id: null, username: 'Yerel', role: 'admin', planId: null, maxPlayers: null, expiresAt: null, disabled: false });

    hub.statusHooks.push((managerName, status) => this.onStatus(managerName, status));
    this.timer = setInterval(() => {
      this.tickPeriodic().catch(() => {});
    }, 5000);
    this.timer.unref?.();
  }

  close() {
    if (this.timer) clearInterval(this.timer);
    this.timer = null;
  }

  // ------------------------------------------------------------------ CRUD

  normalizePayload(body, existing = null) {
    const name = String(body.name ?? existing?.name ?? '').trim();
    if (!name || name.length > 80) throw new Error('Tetikleyici adı 1-80 karakter olmalı');
    const dup = this.repo.findTriggerByName(name);
    if (dup && dup.id !== existing?.id) throw new Error(`Bu isimde tetikleyici zaten var: ${name}`);

    const enabled = body.enabled !== undefined ? !!body.enabled : (existing?.enabled ?? true);
    const scopeRaw = body.scopeType ?? existing?.scopeType ?? 'all';
    const scopeType = VALID_SCOPE_TYPES.has(scopeRaw) ? scopeRaw : 'all';
    const groupId = scopeType === 'group' ? String(body.groupId ?? existing?.groupId ?? '') : '';
    const targets = scopeType === 'characters' ? cleanTargets(body.targets ?? existing?.targets) : [];
    const evRaw = body.eventType ?? existing?.eventType ?? 'item_gained';
    const eventType = VALID_EVENT_TYPES.has(evRaw) ? evRaw : 'item_gained';
    const eventConfig = cleanEventConfig(eventType, body.eventConfig ?? existing?.eventConfig);
    const condition = body.condition !== undefined ? normalizeGroup(body.condition) : normalizeGroup(existing?.condition);
    const templateId = String(body.templateId ?? existing?.templateId ?? '').trim();
    if (!templateId || !this.repo.findTemplate(templateId)) {
      throw new Error('Geçerli bir hedef şablon (templateId) seçmelisiniz');
    }
    const priority = Math.max(1, Math.min(100, Math.round(Number(body.priority ?? existing?.priority ?? 60))));
    const cooldownSec = Math.max(5, Math.min(86400, Math.round(Number(body.cooldownSec ?? existing?.cooldownSec ?? 60))));

    return { name, enabled, scopeType, groupId, targets, eventType, eventConfig, condition, templateId, priority, cooldownSec };
  }

  listTriggers() {
    return this.repo.triggers()
      .sort((a, b) => a.name.localeCompare(b.name, 'tr'))
      .map((t) => ({
        ...t,
        templateName: this.repo.findTemplate(t.templateId)?.name || '(Silinmiş şablon)',
        groupName: t.groupId ? (this.repo.findGroup(t.groupId)?.name || '') : '',
      }));
  }

  async createTrigger(body) {
    const data = this.normalizePayload(body);
    const created = await this.repo.createTrigger({ ...data, lastFiredAt: null });
    return this.listTriggers().find((t) => t.id === created.id) || created;
  }

  async updateTrigger(id, body) {
    const existing = this.repo.findTrigger(id);
    if (!existing) throw new Error('Tetikleyici bulunamadı');
    const data = this.normalizePayload(body, existing);
    await this.repo.updateTrigger(id, data);
    return this.listTriggers().find((t) => t.id === id);
  }

  async deleteTrigger(id) {
    if (!this.repo.findTrigger(id)) throw new Error('Tetikleyici bulunamadı');
    await this.repo.deleteTrigger(id);
    return { ok: true };
  }

  // ------------------------------------------------------------------ Kapsam & Cooldown yardımcıları

  matchesScope(trigger, managerName, playerName) {
    if (trigger.scopeType === 'all') return true;
    if (trigger.scopeType === 'group') {
      const g = this.repo.findGroup(trigger.groupId);
      if (!g) return false;
      return (g.members || []).some((m) => m.manager === managerName && m.player === playerName);
    }
    if (trigger.scopeType === 'characters') {
      return (trigger.targets || []).some((t) => t.manager === managerName && t.player === playerName);
    }
    return false;
  }

  memberRoleFor(managerName, playerName) {
    for (const g of this.repo.groups()) {
      const m = (g.members || []).find((x) => x.manager === managerName && x.player === playerName);
      if (m) return { role: m.role || '', groupId: g.id };
    }
    return { role: '', groupId: '' };
  }

  isOnCooldown(trigger, charKey, now) {
    const ck = `${trigger.id}\n${charKey}`;
    const last = this.cooldowns.get(ck) || 0;
    return (now - last) < (Math.max(5, trigger.cooldownSec || 60) * 1000);
  }

  alreadyQueuedOrRunning(managerName, playerName, templateId) {
    return this.repo.taskRuns().some((r) =>
      r.manager === managerName
      && r.player === playerName
      && r.templateId === templateId
      && (r.status === 'running' || r.status === 'queued' || r.status === 'awaiting_recovery'),
    );
  }

  async fireTrigger(trigger, managerName, player, { details = null, event = null, bypassCooldown = false } = {}) {
    const charKey = memberKey(managerName, player.name);
    const now = Date.now();
    if (!bypassCooldown && this.isOnCooldown(trigger, charKey, now)) return { fired: false, reason: 'cooldown' };
    if (this.alreadyQueuedOrRunning(managerName, player.name, trigger.templateId)) {
      return { fired: false, reason: 'already_queued' };
    }
    const { role, groupId } = this.memberRoleFor(managerName, player.name);
    let invDetails = details;
    if (!invDetails && needsInventoryDetails(trigger.condition)) {
      invDetails = await this.templates.fetchDetails(managerName, player.name);
    }
    const ctx = buildContext(player, { details: invDetails, member: { role }, event });
    const evalRes = evaluateCondition(trigger.condition, ctx);
    if (!evalRes.passed) return { fired: false, reason: evalRes.reasons.join('; ') };

    this.cooldowns.set(`${trigger.id}\n${charKey}`, now);
    await this.repo.updateTrigger(trigger.id, { lastFiredAt: now }).catch(() => {});
    const res = await this.templates.enqueue(this.localAccount, trigger.templateId, {
      groupId: trigger.groupId || groupId || '',
      targets: [{ manager: managerName, player: player.name, characterName: ctx.characterName }],
      priority: trigger.priority,
      staggerMs: 0,
      source: `trigger:${trigger.name}`,
    });
    this.hub.broadcast?.({
      type: 'trigger.fired',
      triggerId: trigger.id,
      triggerName: trigger.name,
      characterName: ctx.characterName,
      templateId: trigger.templateId,
      event,
      at: now,
    });
    return { fired: true, runs: res.runs };
  }

  // Manuel test tetikleme (UI'dan "Test Tetikle")
  async testFire(id) {
    const trigger = this.repo.findTrigger(id);
    if (!trigger) throw new Error('Tetikleyici bulunamadı');
    const results = [];
    for (const manager of this.hub.managers.values()) {
      if (!manager.online) continue;
      for (const p of manager.status?.players || []) {
        if (p.stage !== 'InGame') continue;
        if (!this.matchesScope(trigger, manager.name, p.name)) continue;
        const r = await this.fireTrigger(trigger, manager.name, p, { event: { manualTest: true }, bypassCooldown: true });
        results.push({ manager: manager.name, player: p.name, characterName: p.info?.characterName || p.name, ...r });
      }
    }
    return { triggerId: trigger.id, matched: results.length, firedCount: results.filter((r) => r.fired).length, results };
  }

  // ------------------------------------------------------------------ Canlı durum & periyodik izleme

  onStatus(managerName, status) {
    const players = status?.players || [];
    if (!players.length) return;
    const enabled = this.repo.triggers().filter((t) => t.enabled);

    for (const p of players) {
      const key = memberKey(managerName, p.name);
      const prev = this.charSnap.get(key);
      const info = p.info || {};
      const w = p.world || {};
      const invTotal = info.inventoryTotal || 28;
      const invFree = Math.max(0, invTotal - (info.inventoryUsed || 0));
      const level = Number(info.level || w.level || 0);
      const zone = w.zone != null ? Number(w.zone) : null;

      if (p.stage !== 'InGame') {
        this.charSnap.set(key, { stage: p.stage, level: 0, zone: null, invFree: 28, itemCounts: null });
        continue;
      }

      const firstInGame = !prev || prev.stage !== 'InGame';
      const nextSnap = {
        stage: 'InGame',
        level,
        zone,
        invFree,
        itemCounts: prev?.itemCounts || null,
      };
      this.charSnap.set(key, nextSnap);
      if (!enabled.length) continue;

      for (const trig of enabled) {
        if (!this.matchesScope(trig, managerName, p.name)) continue;
        const cfg = trig.eventConfig || {};

        if (trig.eventType === 'level_reached' && !firstInGame) {
          const minL = Number(cfg.minLevel) || 1;
          if (level > prev.level && level >= minL) {
            this.fireTrigger(trig, managerName, p, { event: { type: 'level_reached', from: prev.level, to: level } }).catch(() => {});
          }
        } else if (trig.eventType === 'zone_entered' && !firstInGame) {
          if (zone != null && zone !== prev.zone && (cfg.zone == null || Number(cfg.zone) === zone)) {
            this.fireTrigger(trig, managerName, p, { event: { type: 'zone_entered', from: prev.zone, to: zone } }).catch(() => {});
          }
        } else if (trig.eventType === 'inv_low') {
          const maxFree = Number(cfg.maxInvFree ?? 3);
          const crossed = firstInGame ? invFree <= maxFree : (prev.invFree > maxFree && invFree <= maxFree);
          if (crossed) {
            this.fireTrigger(trig, managerName, p, { event: { type: 'inv_low', invFree } }).catch(() => {});
          }
        } else if (trig.eventType === 'market_match') {
          const wantedId = Number(cfg.itemId) || 0;
          if (wantedId > 0 && Array.isArray(w.merchants)) {
            const found = w.merchants.find((m) => !m.buying && Array.isArray(m.vitrine) && m.vitrine.some((v) => Number(v) === wantedId));
            if (found) {
              this.fireTrigger(trig, managerName, p, { event: { type: 'market_match', itemId: wantedId, merchantId: found.id } }).catch(() => {});
            }
          }
        } else if (trig.eventType === 'boss_spotted') {
          const liveBosses = Array.isArray(w.bosses) ? w.bosses : [];
          if (liveBosses.length > 0) {
            const filter = String(cfg.bossName || '').trim().toLowerCase();
            const found = filter
              ? liveBosses.find((b) => String(b?.name || '').toLowerCase().includes(filter))
              : liveBosses[0];
            if (found) {
              this.fireTrigger(trig, managerName, p, {
                event: { type: 'boss_spotted', bossId: found.id, bossName: found.name, zone, x: found.x, z: found.z },
              }).catch(() => {});
            }
          }
        }
      }
    }
  }

  async tickPeriodic() {
    const enabled = this.repo.triggers().filter((t) => t.enabled);
    if (!enabled.length) return;
    const now = Date.now();

    // 1) Periyodik tetikleyiciler
    const periodicTrigs = enabled.filter((t) => t.eventType === 'periodic');
    for (const trig of periodicTrigs) {
      const intervalMs = Math.max(15, Number(trig.eventConfig?.intervalSec) || 300) * 1000;
      for (const manager of this.hub.managers.values()) {
        if (!manager.online) continue;
        for (const p of manager.status?.players || []) {
          if (p.stage !== 'InGame') continue;
          if (!this.matchesScope(trig, manager.name, p.name)) continue;
          const ck = `${trig.id}\n${memberKey(manager.name, p.name)}`;
          const last = this.cooldowns.get(ck) || 0;
          if (now - last >= intervalMs) {
            await this.fireTrigger(trig, manager.name, p, { event: { type: 'periodic' }, bypassCooldown: true }).catch(() => {});
          }
        }
      }
    }

    // 2) Envanter diff ile Drop / Eşya Kazanımı (item_gained) — yalnızca etkin item_gained tetikleyicisi varsa detay çekilir
    const dropTrigs = enabled.filter((t) => t.eventType === 'item_gained');
    if (!dropTrigs.length || this.invPolling) return;
    this.invPolling = true;
    try {
      for (const manager of this.hub.managers.values()) {
        if (!manager.online) continue;
        for (const p of manager.status?.players || []) {
          if (p.stage !== 'InGame') continue;
          const matching = dropTrigs.filter((t) => this.matchesScope(t, manager.name, p.name));
          if (!matching.length) continue;
          const details = await this.templates.fetchDetails(manager.name, p.name);
          if (!details || !Array.isArray(details.inventory)) continue;

          const curCounts = new Map();
          for (const it of details.inventory) {
            if (!it?.id) continue;
            const id = Number(it.id);
            curCounts.set(id, (curCounts.get(id) || 0) + Math.max(1, Number(it.count) || 1));
          }
          const key = memberKey(manager.name, p.name);
          const snap = this.charSnap.get(key) || { stage: 'InGame', itemCounts: null };
          const prevCounts = snap.itemCounts;
          snap.itemCounts = curCounts;
          this.charSnap.set(key, snap);
          if (!prevCounts) continue; // ilk baseline anı: mevcut eşyaları yeni drop sayma

          // Artışları hesapla
          const gained = [];
          for (const [itemId, cnt] of curCounts.entries()) {
            const delta = cnt - (prevCounts.get(itemId) || 0);
            if (delta > 0) gained.push({ itemId, delta, total: cnt });
          }
          if (!gained.length) continue;

          for (const trig of matching) {
            const wantedId = Number(trig.eventConfig?.itemId) || 0;
            const minDelta = Math.max(1, Number(trig.eventConfig?.minDelta) || 1);
            const hit = wantedId > 0
              ? gained.find((g) => g.itemId === wantedId && g.delta >= minDelta)
              : gained.find((g) => g.delta >= minDelta);
            if (hit) {
              await this.fireTrigger(trig, manager.name, p, {
                details,
                event: { type: 'item_gained', itemId: hit.itemId, delta: hit.delta, total: hit.total },
              }).catch(() => {});
            }
          }
        }
      }
    } finally {
      this.invPolling = false;
    }
  }
}

module.exports = { TriggerWatcher, EVENT_TYPE_META, VALID_SCOPE_TYPES, VALID_EVENT_TYPES };
