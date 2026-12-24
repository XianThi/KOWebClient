'use strict';

// Filo / Parti Grupları servisi:
// - Kalıcı gruplar (SQLite: groups), lider ataması ve üye canlı durum özetleri
// - Kademeli (staggered) toplu komut yürütme (Login, Relog, Çık, Yürü, Gate, Town, Otur, Bot)
// - Tek tıkla 8'li parti + takip + lider hedefi (assist) kurulumu
// - Çapraz-Manager lider hedef aktarımı (Web hub statusHooks üzerinden farklı Manager'lardaki üyelere assistant.leaderTarget)

const DEFAULT_POLICY = {
  follow: true,
  followDistance: 4,
  assist: true,
  crossManagerAssist: true,
  autoRejoinOnRestart: true,
  recoveryTimeoutSec: 60,
  staggerMs: 500,
  autoNoah: {
    enabled: false,
    mode: 'town',
    minGold: 50000,
    targetGold: 200000,
    donorReserve: 350000,
    cooldownSec: 90,
  },
};

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const memberKey = (manager, player) => `${String(manager || '').trim()}\n${String(player || '').trim()}`;

function cleanPolicy(raw) {
  const p = raw && typeof raw === 'object' ? raw : {};
  const an = p.autoNoah && typeof p.autoNoah === 'object' ? p.autoNoah : {};
  const minGold = Math.max(0, Math.round(Number(an.minGold ?? DEFAULT_POLICY.autoNoah.minGold)));
  const targetGold = Math.max(minGold + 1000, Math.round(Number(an.targetGold ?? DEFAULT_POLICY.autoNoah.targetGold)));
  const donorReserve = Math.max(0, Math.round(Number(an.donorReserve ?? DEFAULT_POLICY.autoNoah.donorReserve)));
  return {
    follow: p.follow !== undefined ? !!p.follow : DEFAULT_POLICY.follow,
    followDistance: Math.max(1, Math.min(30, Number(p.followDistance) || DEFAULT_POLICY.followDistance)),
    assist: p.assist !== undefined ? !!p.assist : DEFAULT_POLICY.assist,
    crossManagerAssist: p.crossManagerAssist !== undefined ? !!p.crossManagerAssist : DEFAULT_POLICY.crossManagerAssist,
    autoRejoinOnRestart: p.autoRejoinOnRestart !== undefined ? !!p.autoRejoinOnRestart : DEFAULT_POLICY.autoRejoinOnRestart,
    recoveryTimeoutSec: Math.max(5, Math.min(600, Math.round(Number(p.recoveryTimeoutSec) || DEFAULT_POLICY.recoveryTimeoutSec))),
    staggerMs: Math.max(0, Math.min(10000, Math.round(Number(p.staggerMs ?? DEFAULT_POLICY.staggerMs)))),
    autoNoah: {
      enabled: !!an.enabled,
      mode: an.mode === 'inplace' ? 'inplace' : 'town',
      minGold,
      targetGold,
      donorReserve,
      cooldownSec: Math.max(15, Math.min(3600, Math.round(Number(an.cooldownSec ?? DEFAULT_POLICY.autoNoah.cooldownSec)))),
    },
  };
}

function cleanMembers(list) {
  if (!Array.isArray(list)) return [];
  const seen = new Set();
  const out = [];
  for (const item of list) {
    if (!item || typeof item !== 'object') continue;
    const manager = String(item.manager || '').trim();
    const player = String(item.player || '').trim();
    if (!manager || !player) continue;
    const key = memberKey(manager, player);
    if (seen.has(key)) continue;
    seen.add(key);
    out.push({
      manager,
      player,
      characterName: String(item.characterName || '').trim(),
      role: String(item.role || '').trim().slice(0, 32),
    });
    if (out.length >= 32) break;
  }
  return out;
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

class FleetService {
  constructor({ repo, hub, access, automation }) {
    this.repo = repo;
    this.hub = hub;
    this.access = access;
    this.automation = automation;
    this.relayedTargets = new Map(); // followerKey -> { targetId, at }
    hub.statusHooks.push((managerName, status) => this.onStatus(managerName, status));
  }

  livePlayer(managerName, playerName) {
    const manager = this.hub.managers.get(managerName);
    if (!manager?.online) return { managerOnline: false, player: null };
    const player = (manager.status?.players || []).find((p) => p.name === playerName) || null;
    return { managerOnline: true, player };
  }

  availablePlayers() {
    const map = new Map();
    for (const manager of this.hub.managers.values()) {
      for (const p of manager.status?.players || []) {
        const key = memberKey(manager.name, p.name);
        const info = p.info || {};
        const w = p.world || {};
        map.set(key, {
          key,
          manager: manager.name,
          managerOnline: !!manager.online,
          player: p.name,
          characterName: info.characterName || p.name,
          stage: p.stage || 'Offline',
          serverName: p.serverName || String(info.zone || '').split(' / ')[0].trim(),
          level: info.level || 0,
          className: info.class || '',
          race: info.race || '',
          zone: w.zone ?? null,
          zoneName: w.zoneName || '',
          isKo1298: !!(w.isKo1298 || w.navigation?.profile === 'ko_1298'),
        });
      }
    }
    for (const c of this.repo.characters()) {
      if (!c.manager || !c.name) continue;
      const key = memberKey(c.manager, c.name);
      if (map.has(key)) continue;
      const server = this.repo.findServer(c.serverId);
      const ga = c.gameAccountId ? this.repo.findGameAccount(c.gameAccountId) : null;
      map.set(key, {
        key,
        manager: c.manager,
        managerOnline: !!this.hub.managers.get(c.manager)?.online,
        player: c.name,
        characterName: ga?.characterName || c.name,
        stage: 'Offline',
        serverName: server?.name || '',
        level: 0,
        className: '',
        race: '',
        zone: null,
        zoneName: '',
        isKo1298: server?.config?.profile === 'ko_1298',
      });
    }
    return [...map.values()].sort((a, b) => a.manager.localeCompare(b.manager, 'tr') || a.characterName.localeCompare(b.characterName, 'tr'));
  }

  viewGroup(group) {
    const policy = cleanPolicy(group.policy);
    const members = (group.members || []).map((m) => {
      const key = memberKey(m.manager, m.player);
      const { managerOnline, player } = this.livePlayer(m.manager, m.player);
      const info = player?.info || {};
      const w = player?.world || {};
      const party = Array.isArray(w.party) ? w.party : [];
      const selfId = w.selfId || 0;
      const selfMember = party.find((pm) => pm.id === selfId);
      const characterName = info.characterName || m.characterName || m.player;
      return {
        key,
        manager: m.manager,
        player: m.player,
        characterName,
        role: m.role || '',
        isGroupLeader: group.leaderKey === key,
        managerOnline,
        loaded: !!player,
        stage: player?.stage || 'Offline',
        serverName: player?.serverName || String(info.zone || '').split(' / ')[0].trim(),
        level: info.level || 0,
        className: info.class || '',
        race: info.race || '',
        hp: info.hp || 0,
        maxHp: info.maxHp || 0,
        mp: info.mp || 0,
        maxMp: info.maxMp || 0,
        gold: info.gold || 0,
        zone: w.zone ?? null,
        zoneName: w.zoneName || '',
        position: w.position || null,
        dead: !!w.dead,
        sitting: !!w.sitting,
        inParty: party.length > 0,
        partyCount: party.length,
        isPartyLeader: !!selfMember?.leader,
        botRunning: !!w.assistant?.running,
        active: !!w.assistant?.active,
        assistantStatus: w.assistant?.status || '',
        target: w.target || null,
        isKo1298: !!(w.isKo1298 || w.navigation?.profile === 'ko_1298'),
      };
    });
    const managers = [...new Set(members.map((m) => m.manager))];
    const stats = {
      total: members.length,
      online: members.filter((m) => m.loaded).length,
      inGame: members.filter((m) => m.stage === 'InGame').length,
      inParty: members.filter((m) => m.inParty).length,
      botsRunning: members.filter((m) => m.botRunning).length,
      managers,
      multiManager: managers.length > 1,
    };
    return {
      id: group.id,
      name: group.name,
      leaderKey: group.leaderKey || '',
      note: group.note || '',
      policy,
      members,
      stats,
      createdAt: group.createdAt,
    };
  }

  listGroups() {
    return this.repo.groups()
      .sort((a, b) => a.name.localeCompare(b.name, 'tr'))
      .map((g) => this.viewGroup(g));
  }

  normalizeGroupPayload(body, existing = null) {
    const name = String(body.name ?? existing?.name ?? '').trim();
    if (!name || name.length > 64) throw new Error('Grup adı 1-64 karakter olmalı');
    const dup = this.repo.findGroupByName(name);
    if (dup && dup.id !== existing?.id) throw new Error(`Bu isimde grup zaten var: ${name}`);
    const members = body.members !== undefined ? cleanMembers(body.members) : (existing?.members || []);
    let leaderKey = body.leaderKey !== undefined ? String(body.leaderKey || '') : (existing?.leaderKey || '');
    if (leaderKey && !members.some((m) => memberKey(m.manager, m.player) === leaderKey)) leaderKey = '';
    if (!leaderKey && members.length) leaderKey = memberKey(members[0].manager, members[0].player);
    const policy = cleanPolicy(body.policy !== undefined ? { ...(existing?.policy || {}), ...body.policy } : existing?.policy);
    const note = body.note !== undefined ? String(body.note || '').slice(0, 250) : (existing?.note || '');
    return { name, leaderKey, members, policy, note };
  }

  async createGroup(body) {
    const data = this.normalizeGroupPayload(body);
    const created = await this.repo.createGroup(data);
    return this.viewGroup(created);
  }

  async updateGroup(id, body) {
    const existing = this.repo.findGroup(id);
    if (!existing) throw new Error('Grup bulunamadı');
    const data = this.normalizeGroupPayload(body, existing);
    const updated = await this.repo.updateGroup(id, data);
    return this.viewGroup(updated);
  }

  async deleteGroup(id) {
    const existing = this.repo.findGroup(id);
    if (!existing) throw new Error('Grup bulunamadı');
    await this.repo.deleteGroup(id);
    return { ok: true };
  }

  // ------------------------------------------------------------------ Toplu komut yürütme

  resolveTargets({ groupId, targets }) {
    if (Array.isArray(targets) && targets.length) {
      return cleanMembers(targets);
    }
    if (groupId) {
      const group = this.repo.findGroup(groupId);
      if (!group) throw new Error('Grup bulunamadı');
      return group.members || [];
    }
    throw new Error('Grup veya hedef karakter listesi gerekli');
  }

  async runSingle(account, target, command, args = {}) {
    const { manager, player } = target;
    const live = this.livePlayer(manager, player);
    const characterName = live.player?.info?.characterName || target.characterName || player;
    if (!live.managerOnline) return { manager, player, characterName, ok: false, error: 'Manager çevrimdışı' };
    if (!live.player) return { manager, player, characterName, ok: false, error: 'Karakter Manager\'da yüklü değil' };

    try {
      if (command === 'login') {
        if (live.player.stage !== 'Offline') return { manager, player, characterName, ok: true, skipped: true, data: { stage: live.player.stage } };
        const r = await this.access.execute(account, manager, 'player.login', { name: player, ...args });
        return { manager, player, characterName, ok: !!r.ok, error: r.error, data: r.data };
      }
      if (command === 'relog') {
        const r = await this.access.execute(account, manager, 'player.relog', { name: player });
        return { manager, player, characterName, ok: !!r.ok, error: r.error, data: r.data };
      }
      if (command === 'logout') {
        if (live.player.stage === 'Offline') return { manager, player, characterName, ok: true, skipped: true };
        const r = await this.access.execute(account, manager, 'player.disconnect', { name: player });
        return { manager, player, characterName, ok: !!r.ok, error: r.error, data: r.data };
      }
      if (live.player.stage !== 'InGame') {
        return { manager, player, characterName, ok: false, error: `Oyunda değil (${live.player.stage})` };
      }
      if (command === 'assistant.active') {
        const identity = this.identityOf(live.player);
        if (!identity) return { manager, player, characterName, ok: false, error: 'Sunucu/karakter kimliği hazır değil' };
        const current = this.automation.settingsFor(identity.serverName, identity.characterName);
        current.assistant.enabled = !!args.enabled;
        const saved = await this.automation.save(identity, account?.id || null, current);
        const r = await this.automation.pushSection(manager, player, saved, 'assistant');
        return { manager, player, characterName, ok: !!r.ok, error: r.error, data: { active: saved.assistant.enabled } };
      }
      const actionMap = {
        'assistant.start': ['assistant.start', {}],
        'assistant.stop': ['assistant.stop', {}],
        'move.to': ['move.to', { x: Number(args.x), z: Number(args.z) }],
        'move.stop': ['move.stop', {}],
        'gate.go': ['gate.go', args],
        'warp.select': ['warp.select', { warpId: Number(args.warpId) }],
        'player.town': ['player.town', {}],
        'player.sit': ['player.sit', { sit: !!args.sit }],
        'party.leave': ['party.leave', {}],
        'action': [String(args.action || ''), args.args || {}],
      };
      const entry = actionMap[command];
      if (!entry || !entry[0]) return { manager, player, characterName, ok: false, error: `Bilinmeyen toplu komut: ${command}` };
      const r = await this.access.execute(account, manager, 'player.action', { name: player, action: entry[0], args: entry[1] });
      return { manager, player, characterName, ok: !!r.ok, error: r.error, data: r.data };
    } catch (err) {
      return { manager, player, characterName, ok: false, error: err.message };
    }
  }

  async runBatch(account, { groupId, targets, command, args = {}, staggerMs }) {
    const list = this.resolveTargets({ groupId, targets });
    if (!list.length) throw new Error('Hedef karakter yok');
    const group = groupId ? this.repo.findGroup(groupId) : null;
    const defaultDelay = command === 'login' ? 1200 : cleanPolicy(group?.policy).staggerMs;
    const delay = Math.max(0, Math.min(10000, Number(staggerMs ?? defaultDelay)));
    const results = [];
    for (let i = 0; i < list.length; i++) {
      if (i > 0 && delay > 0) await sleep(delay);
      results.push(await this.runSingle(account, list[i], command, args));
    }
    const okCount = results.filter((r) => r.ok).length;
    return { command, total: results.length, okCount, failCount: results.length - okCount, results };
  }

  identityOf(player) {
    const characterName = player?.info?.characterName;
    const serverName = String(player?.info?.zone || '').split(' / ')[0].trim();
    return characterName && serverName ? { serverName, characterName } : null;
  }

  // ------------------------------------------------------------------ Tek tıkla 8'li parti kurulumu

  async setupParty(account, groupId, opts = {}) {
    const group = this.repo.findGroup(groupId);
    if (!group) throw new Error('Grup bulunamadı');
    const policy = cleanPolicy(opts.policy ? { ...group.policy, ...opts.policy } : group.policy);
    const view = this.viewGroup(group);
    if (view.members.length < 2) throw new Error('Parti kurmak için grupta en az 2 karakter olmalı');
    const leader = view.members.find((m) => m.isGroupLeader) || view.members[0];
    const followers = view.members.filter((m) => m.key !== leader.key).slice(0, 7); // KO partisi en fazla 8 kişi
    const leaderName = leader.characterName;
    const followerNames = followers.map((f) => f.characterName).filter(Boolean);
    const results = [];

    // 1) Önce takipçilere otomatik kabul (lider adına göre -> çapraz-Manager uyumlu) + takip + assist ayarları yazılır
    for (const f of followers) {
      const live = this.livePlayer(f.manager, f.player);
      const id = live.player ? this.identityOf(live.player) : null;
      if (!live.managerOnline || !live.player || live.player.stage !== 'InGame' || !id) {
        results.push({ manager: f.manager, player: f.player, characterName: f.characterName, role: 'member', ok: false, error: 'Oyunda değil' });
        continue;
      }
      try {
        const s = this.automation.settingsFor(id.serverName, id.characterName);
        s.requests.party.invite = false;
        s.requests.party.autoAccept = true;
        s.requests.party.acceptManager = true;
        s.requests.party.allowedNames = uniqueNames(s.requests.party.allowedNames, [leaderName]);
        s.assistant.enabled = true;
        s.assistant.party.follow = policy.follow;
        s.assistant.party.followDistance = policy.followDistance;
        s.assistant.party.assist = policy.assist;
        if (policy.assist) s.assistant.attack.selectionMode = 'leader';
        else if (s.assistant.attack.selectionMode === 'leader') s.assistant.attack.selectionMode = 'automatic';
        const saved = await this.automation.save(id, account?.id || null, s);
        const r1 = await this.automation.pushSection(f.manager, f.player, saved, 'requests');
        const r2 = await this.automation.pushSection(f.manager, f.player, saved, 'assistant');
        if (opts.startBot) await this.access.execute(account, f.manager, 'player.action', { name: f.player, action: 'assistant.start', args: {} });
        results.push({ manager: f.manager, player: f.player, characterName: f.characterName, role: 'member', ok: !!(r1.ok && r2.ok), error: r1.error || r2.error });
      } catch (err) {
        results.push({ manager: f.manager, player: f.player, characterName: f.characterName, role: 'member', ok: false, error: err.message });
      }
    }

    // 2) Lidere üye davet listesi yazılır ve çevrimiçi üyelere davet gönderilir
    const leaderLive = this.livePlayer(leader.manager, leader.player);
    const leaderId = leaderLive.player ? this.identityOf(leaderLive.player) : null;
    if (!leaderLive.managerOnline || !leaderLive.player || leaderLive.player.stage !== 'InGame' || !leaderId) {
      results.unshift({ manager: leader.manager, player: leader.player, characterName: leaderName, role: 'leader', ok: false, error: 'Lider oyunda değil' });
    } else {
      try {
        const ls = this.automation.settingsFor(leaderId.serverName, leaderId.characterName);
        ls.requests.party.invite = true;
        ls.requests.party.inviteNames = uniqueNames([], followerNames);
        // Liderde eski takipçi ayarları (lider takip, lider hedefi) kalmasın -> otomatik kapat
        ls.assistant.enabled = true;
        ls.assistant.party.follow = false;
        ls.assistant.party.assist = false;
        if (ls.assistant.attack.selectionMode === 'leader') ls.assistant.attack.selectionMode = 'automatic';
        const saved = await this.automation.save(leaderId, account?.id || null, ls);
        const r1 = await this.automation.pushSection(leader.manager, leader.player, saved, 'requests');
        const r2 = await this.automation.pushSection(leader.manager, leader.player, saved, 'assistant');
        if (opts.startBot) await this.access.execute(account, leader.manager, 'player.action', { name: leader.player, action: 'assistant.start', args: {} });
        const inLeaderParty = new Set((leaderLive.player.world?.party || []).map((pm) => String(pm.name || '').toLowerCase()));
        let invited = 0;
        if (opts.invite !== false) {
          for (const f of followers) {
            if (f.stage !== 'InGame' || inLeaderParty.has(f.characterName.toLowerCase())) continue;
            if (invited > 0) await sleep(Math.max(400, policy.staggerMs));
            const inv = await this.access.execute(account, leader.manager, 'player.action', { name: leader.player, action: 'party.invite', args: { name: f.characterName } });
            if (inv.ok) invited++;
          }
        }
        results.unshift({ manager: leader.manager, player: leader.player, characterName: leaderName, role: 'leader', ok: !!(r1.ok && r2.ok), error: r1.error || r2.error, invited });
      } catch (err) {
        results.unshift({ manager: leader.manager, player: leader.player, characterName: leaderName, role: 'leader', ok: false, error: err.message });
      }
    }

    return {
      groupId: group.id,
      leader: leaderName,
      policy,
      okCount: results.filter((r) => r.ok).length,
      total: results.length,
      results,
    };
  }

  // ------------------------------------------------------------------ Çapraz-Manager lider hedef aktarımı

  onStatus(managerName, status) {
    const players = status?.players || [];
    if (!players.length) return;
    const byName = new Map(players.map((p) => [p.name, p]));
    const now = Date.now();

    for (const group of this.repo.groups()) {
      const policy = cleanPolicy(group.policy);
      if ((!policy.assist && !policy.follow) || !group.leaderKey) continue;
      const [leaderManager, leaderPlayer] = group.leaderKey.split('\n');
      if (leaderManager !== managerName) continue;
      const leader = byName.get(leaderPlayer);
      if (!leader || leader.stage !== 'InGame') continue;
      const lw = leader.world || {};
      const t = lw.target;
      const relayTarget = policy.assist && policy.crossManagerAssist && t && t.id > 0 && (!t.hpKnown || t.hp > 0) ? Number(t.id) : -1;
      const leaderOnTrip = Boolean(lw.services?.trip?.active || lw.services?.active);

      for (const m of group.members || []) {
        const fKey = memberKey(m.manager, m.player);
        if (fKey === group.leaderKey) continue;
        // Aynı Manager içi zaten m_peerTarget / m_peerTrip ile sıfır gecikmeli çalışır; farklı Manager'lara Web köprüsü aktarır
        if (m.manager === leaderManager) continue;
        const live = this.livePlayer(m.manager, m.player);
        if (!live.managerOnline || !live.player || live.player.stage !== 'InGame') continue;
        if (lw.zone && live.player.world?.zone && live.player.world.zone !== lw.zone) continue;

        const prev = this.relayedTargets.get(fKey);
        const changed = !prev || prev.targetId !== relayTarget || prev.onTrip !== leaderOnTrip;
        const keepAlive = (relayTarget > 0 || leaderOnTrip) && prev && now - prev.at >= 3500;
        if (!changed && !keepAlive) continue;
        if (!changed && prev && now - prev.at < 400) continue;

        this.relayedTargets.set(fKey, { targetId: relayTarget, onTrip: leaderOnTrip, at: now });
        this.hub.sendCommand(m.manager, 'player.action', {
          name: m.player,
          action: 'assistant.leaderTarget',
          args: { targetId: relayTarget, onTrip: leaderOnTrip, ttlMs: 8000 },
        }).catch(() => {});
      }
    }
  }
}

module.exports = { FleetService, DEFAULT_POLICY, memberKey };
