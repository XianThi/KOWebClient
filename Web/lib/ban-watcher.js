'use strict';

// Ban Tespit, Manager Temizleme ve Arşivleme Servisi:
// - Manager'dan gelen status yayınlarında hesap banı tespit eder (1298 status=4, USKO status=4, 1298 WIZ_HARPY_BAN 0x81).
// - IP/proxy banını ("IP adresi engelli") hesap banından ayırır; masum hesabı yanlışlıkla arşivlemez.
// - Banlı tespit edilen karakteri Manager'dan kaldırır (player.remove), characters ve game_accounts kayıtlarını arşivler.

const ACCOUNT_BAN_RE = /hesap engelli|banl[ıi]|oyun içi ban|account.*block|account.*ban/i;
const IP_BAN_RE = /ip adresi engelli|address.*ban/i;

function isAccountBanMessage(msg) {
  const text = String(msg || '');
  if (!text || IP_BAN_RE.test(text)) return false;
  return ACCOUNT_BAN_RE.test(text);
}

class BanWatcher {
  constructor({ repo, hub }) {
    this.repo = repo;
    this.hub = hub;
    this.inFlight = new Set(); // "manager|playerLower"
    this.recent = new Map();   // "manager|playerLower" -> timestamp ms

    if (hub?.statusHooks) {
      hub.statusHooks.push((managerName, status) => this.onStatus(managerName, status));
    }
  }

  onStatus(managerName, status) {
    const players = Array.isArray(status?.players) ? status.players : [];
    const now = Date.now();
    for (const p of players) {
      if (!p?.name) continue;
      const msg = p.loginError || p.error || p.status || '';
      const failed = p.loginStep === 'Failed' || p.statusLevel === 'error' || p.stage === 'Offline';
      if (!failed || !isAccountBanMessage(msg)) continue;

      const key = `${managerName}|${String(p.name).toLowerCase()}`;
      if (this.inFlight.has(key)) continue;
      const lastAt = this.recent.get(key) || 0;
      if (now - lastAt < 15000) continue;

      this.inFlight.add(key);
      this.recent.set(key, now);
      this.handleBan(managerName, p.name, String(msg)).finally(() => {
        this.inFlight.delete(key);
      });
    }
  }

  async handleBan(managerName, playerName, reason) {
    const now = Date.now();
    const cleanReason = String(reason || 'Hesap engelli (banlı)').slice(0, 200);
    const lowName = String(playerName).toLowerCase();

    // 1. Manager'dan karakteri kaldır (relog / bellek temizliği)
    let removedFromManager = false;
    try {
      const res = await this.hub.sendCommand(managerName, 'player.remove', { name: playerName });
      removedFromManager = !!res?.ok;
    } catch { /* Manager offline olabilir */ }

    // 2. İlgili karakter kaydını arşivle ve Manager bağını kopar
    const characters = this.repo.characters().filter((c) =>
      (c.manager === managerName && String(c.name || '').toLowerCase() === lowName)
      || String(c.name || '').toLowerCase() === lowName,
    );
    const linkedAccountIds = new Set();
    for (const ch of characters) {
      if (ch.gameAccountId) linkedAccountIds.add(ch.gameAccountId);
      await this.repo.updateCharacter(ch.id, {
        manager: null,
        activeProxyId: null,
        archived: true,
        archivedAt: now,
        archivedReason: cleanReason,
      });
    }

    // 2b. Parti / grup listelerinden temizle (lider banlandıysa sıradaki üyeye devret)
    const namesToClean = new Set([lowName]);
    for (const ch of characters) if (ch.name) namesToClean.add(String(ch.name).toLowerCase());
    const cleanedGroups = await this.removeFromGroups(namesToClean, managerName);

    // 3. Bağlı oyun hesabını (game_accounts) pasifleştir ve arşivle
    for (const acc of this.repo.gameAccounts()) {
      const matchId = linkedAccountIds.has(acc.id);
      const matchName = String(acc.account || '').toLowerCase() === lowName
        || String(acc.characterName || '').toLowerCase() === lowName;
      if (!matchId && !matchName) continue;
      await this.repo.updateGameAccount(acc.id, {
        isActive: false,
        archived: true,
        archivedAt: now,
        archivedReason: cleanReason,
      });
    }

    const grpNote = cleanedGroups > 0 ? `, ${cleanedGroups} gruptan çıkarıldı` : '';
    const logMsg = `[ban] ${playerName} banlı tespit edildi (${cleanReason}) -> Manager'dan temizlendi${removedFromManager ? '' : ' (çevrimdışı)'}${grpNote} ve arşivlendi`;
    console.warn(logMsg);
    const mgr = this.hub.managers.get(managerName);
    if (mgr) {
      this.hub.pushLog(mgr, { level: 'warning', message: logMsg, time: now, source: 'web' });
    }
    this.hub.broadcast({ type: 'banArchived', manager: managerName, player: playerName, reason: cleanReason, archivedAt: now });
  }

  async archiveGameAccount(id, reason = 'Manuel arşivlendi') {
    const acc = this.repo.findGameAccount(id);
    if (!acc) return null;
    const now = Date.now();
    const cleanReason = String(reason || 'Manuel arşivlendi').trim().slice(0, 200);
    const linkedChars = this.repo.characters().filter((c) => c.gameAccountId === acc.id);
    const namesToClean = new Set();
    if (acc.characterName) namesToClean.add(String(acc.characterName).toLowerCase());
    if (acc.account) namesToClean.add(String(acc.account).toLowerCase());
    for (const ch of linkedChars) {
      if (ch.name) namesToClean.add(String(ch.name).toLowerCase());
      if (ch.manager && ch.name) {
        await this.hub.sendCommand(ch.manager, 'player.remove', { name: ch.name }).catch(() => {});
      }
      await this.repo.updateCharacter(ch.id, {
        manager: null,
        activeProxyId: null,
        archived: true,
        archivedAt: now,
        archivedReason: cleanReason,
      });
    }
    await this.removeFromGroups(namesToClean);
    return this.repo.updateGameAccount(acc.id, {
      isActive: false,
      archived: true,
      archivedAt: now,
      archivedReason: cleanReason,
    });
  }

  async unarchiveGameAccount(id) {
    const acc = this.repo.findGameAccount(id);
    if (!acc) return null;
    const linkedChars = this.repo.characters().filter((c) => c.gameAccountId === acc.id && c.archived);
    for (const ch of linkedChars) {
      await this.repo.updateCharacter(ch.id, {
        archived: false,
        archivedAt: null,
        archivedReason: '',
      });
    }
    return this.repo.updateGameAccount(acc.id, {
      isActive: true,
      archived: false,
      archivedAt: null,
      archivedReason: '',
    });
  }

  async archiveCharacter(id, reason = 'Manuel arşivlendi') {
    const ch = this.repo.findCharacter(id);
    if (!ch) return null;
    const now = Date.now();
    const cleanReason = String(reason || 'Manuel arşivlendi').trim().slice(0, 200);
    if (ch.manager && ch.name) {
      await this.hub.sendCommand(ch.manager, 'player.remove', { name: ch.name }).catch(() => {});
    }
    if (ch.name) {
      await this.removeFromGroups(new Set([String(ch.name).toLowerCase()]), ch.manager || null);
    }
    return this.repo.updateCharacter(ch.id, {
      manager: null,
      activeProxyId: null,
      archived: true,
      archivedAt: now,
      archivedReason: cleanReason,
    });
  }

  async unarchiveCharacter(id) {
    const ch = this.repo.findCharacter(id);
    if (!ch) return null;
    return this.repo.updateCharacter(ch.id, {
      archived: false,
      archivedAt: null,
      archivedReason: '',
    });
  }

  async removeFromGroups(lowerNames, managerName = null) {
    if (!lowerNames || lowerNames.size === 0 || !this.repo?.groups) return 0;
    let changedGroups = 0;
    for (const group of this.repo.groups()) {
      const members = Array.isArray(group.members) ? group.members : [];
      const kept = members.filter((m) => {
        const pLow = String(m.player || '').toLowerCase();
        if (!lowerNames.has(pLow)) return true;
        if (managerName && m.manager && m.manager !== managerName) return true;
        return false;
      });
      if (kept.length === members.length) continue;
      let leaderKey = group.leaderKey || '';
      if (leaderKey && !kept.some((m) => `${m.manager}\n${m.player}` === leaderKey)) {
        leaderKey = kept.length ? `${kept[0].manager}\n${kept[0].player}` : '';
      }
      await this.repo.updateGroup(group.id, { members: kept, leaderKey });
      changedGroups++;
    }
    return changedGroups;
  }
}

module.exports = { BanWatcher, isAccountBanMessage };
