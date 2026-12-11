'use strict';

// Karakter otomasyon ayarları: Web saklar (character_settings + item_rule_sets), Manager uygular.
// Karakter oyuna girdiğinde ve ayar değiştiğinde ayarlar player.action ile Manager'a gönderilir; Manager diske yazmaz.

const SECTION_ACTIONS = [
  // [ayar bölümü, Manager eylemi, argüman adı]
  ['assistant', 'assistant.configure', 'profile'],
  ['services', 'services.configure', 'settings'],
  ['requests', 'requests.configure', 'policy'],
  ['chat', 'chat.configure', 'chat'],
];

// Varsayılanlar Manager'daki profil şemasıyla aynı (AssistantProfile::FromJson ...)
function defaultSettings() {
  return {
    assistant: {
      enabled: false,
      autoStart: false,
      hp: { enabled: true, threshold: 50, itemId: 0 },
      mp: { enabled: true, threshold: 30, itemId: 0 },
      buffs: [],
      attack: {
        enabled: false, skillIds: [], debuffSkillIds: [], order: 'configured', skillIntervalMs: 300, basicAttack: true, basicIntervalMs: 0, approach: true,
        radius: 30, monsterFilter: 'all', monsterIds: [], returnToCenter: true, selectionMode: 'automatic', avoidSteal: true, avoid: [],
        ksMode: false, kite: false, reposition: false, spawnAoe: false, aoeMode: 'target', aoeMinMobs: 1, combo35: false,
        pvpEnabled: false, pvpPriority: 'pvp_first', points: [],
      },
      death: { respawn: true, returnToFarm: true, chat: false, chatText: '444' },
      minor: { enabled: false, threshold: 70, intervalMs: 1500 },
      rest: { enabled: false, hpBelow: 40, mp: false, mpBelow: 30, standAbove: 90, idle: false, idleSeconds: 3 },
      party: { heal: false, healThreshold: 60, healSkill: 0, groupHeal: true, groupHealSkill: 0, emergencyHeal: true,
        buffs: [], buffRefreshSeconds: 0, follow: false, followDistance: 4, followSpread: false, assist: false,
        cure: false, partyCure: true, healMembers: [] },
      speedBooster: { enabled: false, percent: 25 },
      useGenie: false,
    },
    services: {
      enabled: false,
      // NPC: { mode: 'nearest', type } bulunulan haritadaki en yakın tür (NpcPosition) | { mode: 'fixed', positionId }
      supply: { enabled: false, npc: { mode: 'nearest', type: 4 }, items: [], repairOnVisit: false },
      repair: { enabled: false, npc: { mode: 'nearest', type: 1 }, thresholdPercent: 20, supplyOnVisit: false, includeInventory: false },
      sell: { enabled: false, npc: { mode: 'nearest', type: 1 }, allExceptProtected: false },
      bank: { enabled: false, npc: { mode: 'nearest', type: 3 } },
      inventoryTrip: { freeSlotsBelow: 2 },
      travel: { townBefore: false, chatBeforeReturn: false, chatText: '444' },
    },
    requests: {
      party: { autoAccept: false, allowedNames: [], declineOthers: false, acceptManager: false, invite: false, inviteNames: [],
        acceptFriends: false, inviteFriends: false },
      trade: { autoDecline: true, autoAccept: false, allowedNames: [] },
      arena: { block: true },
    },
    chat: {
      repeat: { enabled: false, channel: 1, text: '', intervalSeconds: 60 },
      commands: {
        respondBuff: false, respondAc: false, respondResist: false, respondSwift: false,
        requestBuff: false, requestAc: false, requestSwift: false, requestResist: false, join: false,
        buffText: '+++', acText: 'acac', resistText: 'resist', swiftText: 'sw', joinText: 'addme',
        respondCure: false, respondTp: false, respondEscape: false, requestCure: false,
        cureText: 'cure', tpText: '444,tptp', escapeText: '...',
      },
    },
    // Eşya kuralları item_rule_sets'te; burada yalnızca toplama seçenekleri
    loot: {
      enabled: false, coins: true, pickupAll: false, radius: 30, filters: [],
      stackable: false, unique: true, minUpgrade: 0, minPrice: 0, farmAreaOnly: false,
      partySync: false, reLoot: false, reLootThreshold: 5,
    },
  };
}

// Kayıttaki ayarları varsayılanlarla birleştirir (yeni alanlar eski kayıtlarda da bulunur)
function merge(base, value) {
  if (Array.isArray(base) || base === null || typeof base !== 'object') return value === undefined ? base : value;
  const out = { ...base };
  if (value && typeof value === 'object' && !Array.isArray(value)) {
    for (const [k, v] of Object.entries(value)) out[k] = k in base ? merge(base[k], v) : v;
  }
  return out;
}

function identityOf(player) {
  const characterName = player?.info?.characterName;
  const serverName = String(player?.info?.zone || '').split(' / ')[0].trim();
  return characterName && serverName ? { serverName, characterName } : null;
}

class Automation {
  constructor({ repo, hub }) {
    this.repo = repo;
    this.hub = hub;
    this.inGame = new Map(); // "manager/player" -> oyunda mı (geçişte ayarlar gönderilir)
    hub.onStatus = (managerName, status) => this.onStatus(managerName, status);
  }

  settingsFor(serverName, characterName) {
    const stored = this.repo.findCharacterSettingsFor(serverName, characterName);
    return merge(defaultSettings(), stored?.settings || {});
  }

  async save(identity, ownerId, settings) {
    const clean = merge(defaultSettings(), settings || {});
    const existing = this.repo.findCharacterSettingsFor(identity.serverName, identity.characterName);
    if (existing) await this.repo.updateCharacterSettings(existing.id, { settings: clean });
    else await this.repo.createCharacterSettings({ accountId: ownerId || null, ...identity, settings: clean });
    return clean;
  }

  // Durum güncellemesi: oyuna yeni giren karakterlere ayarlar gönderilir
  onStatus(managerName, status) {
    const seen = new Set();
    for (const player of status?.players || []) {
      const key = `${managerName}/${player.name}`;
      seen.add(key);
      const nowInGame = player.stage === 'InGame';
      const was = this.inGame.get(key) || false;
      this.inGame.set(key, nowInGame);
      if (nowInGame && !was) this.pushAll(managerName, player).catch((err) => console.warn(`[otomasyon] ${key}: ${err.message}`));
    }
    for (const key of this.inGame.keys()) if (key.startsWith(`${managerName}/`) && !seen.has(key)) this.inGame.delete(key);
  }

  async action(managerName, playerName, action, args) {
    const result = await this.hub.sendCommand(managerName, 'player.action', { name: playerName, action, args });
    return result;
  }

  // Tüm ayarlar (+ eşya kuralları) Manager'a; bilinmeyen eylemler (eski Manager) sessizce atlanır
  async pushAll(managerName, player) {
    const identity = identityOf(player);
    if (!identity) return;
    const settings = this.settingsFor(identity.serverName, identity.characterName);
    const errors = [];
    for (const [section, action, argName] of SECTION_ACTIONS) {
      const result = await this.action(managerName, player.name, action, { [argName]: settings[section] });
      if (!result.ok && !/Bilinmeyen eylem/.test(result.error || '')) errors.push(`${action}: ${result.error}`);
    }
    await this.pushLoot(managerName, player.name, identity);
    // Oyuna girince bot (saldırı) başlar; Aktif / Pasif profille zaten uygulandı
    if (settings.assistant.autoStart && settings.assistant.attack?.enabled) await this.action(managerName, player.name, 'assistant.start', {});
    if (errors.length) console.warn(`[otomasyon] ${managerName}/${player.name}: ${errors.join('; ')}`);
  }

  async pushSection(managerName, playerName, settings, section) {
    const entry = SECTION_ACTIONS.find(([s]) => s === section);
    if (!entry) return { ok: true };
    return this.action(managerName, playerName, entry[1], { [entry[2]]: settings[section] });
  }

  async pushLoot(managerName, playerName, identity) {
    const set = this.repo.findItemRuleSetFor(identity.serverName, identity.characterName);
    const options = this.settingsFor(identity.serverName, identity.characterName).loot;
    return this.action(managerName, playerName, 'loot.configure', { rules: set?.rules || [], options });
  }

  // Eşya kuralı değişti: setin karakteri hangi Manager'da oyundaysa ona gönderilir
  async pushLootForSet(set) {
    for (const manager of this.hub.managers.values()) {
      for (const player of manager.status?.players || []) {
        const identity = identityOf(player);
        if (player.stage !== 'InGame' || !identity) continue;
        if (identity.serverName.toLowerCase() === set.serverName.toLowerCase()
          && identity.characterName.toLowerCase() === set.characterName.toLowerCase()) {
          await this.pushLoot(manager.name, player.name, identity).catch(() => {});
        }
      }
    }
  }
}

module.exports = { Automation, defaultSettings };
