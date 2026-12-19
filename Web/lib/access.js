'use strict';

// Yetki katmanı. Panel hesapsız çalışır: tek kimlik yerel yöneticidir (api.js LOCAL) ve her şeyi görür / yapar.
// Login/Game adresleri karakterin eşleştirildiği sunucudan alınır.
// Panelden ve REST API'den gelen tüm Manager komutları buradan geçer.

const { PERMISSIONS } = require('./repository');
const { buildManagerProtocolArgs } = require('./server-profiles');

const ALWAYS_ALLOWED = new Set(['ping', 'status', 'player.list', 'player.details']);
const COMMAND_PERMISSION = {
  'player.add': 'players.manage',
  'player.remove': 'players.manage',
  'player.login': 'players.manage',
  'player.game': 'players.manage',
  'player.disconnect': 'players.manage',
  'player.relog': 'players.manage',
  'player.send': 'packet.send',
  'player.action': 'game.control',
  'player.world': 'game.control',
};
const PLAYER_COMMANDS = new Set(['player.remove', 'player.login', 'player.game', 'player.disconnect', 'player.relog', 'player.send', 'player.details',
  'player.action', 'player.world']);

class CommandDenied extends Error {}

class Access {
  constructor({ repo, hub, warp = null }) {
    this.repo = repo;
    this.hub = hub;
    this.warp = warp;
    this.pickServiceServer = (type) => this.repo.serviceServers().find((s) => s.type === type && s.enabled) || null;
  }

  // ---------------------------------------------------------------- Hesap durumu

  isAdmin(account) {
    return account?.role === 'admin';
  }

  permissions(account) {
    return this.isAdmin(account) ? Object.keys(PERMISSIONS) : [];
  }

  can(account, permission) {
    return this.isAdmin(account) || this.permissions(account).includes(permission);
  }

  // Aynı anda Manager'a yüklenebilecek karakter sayısı (null: sınırsız).
  maxPlayers(account) {
    return this.isAdmin(account) ? null : 0;
  }

  loadedCount() {
    return this.repo.characters().filter((c) => c.manager).length;
  }

  owns(account, manager, player) {
    if (this.isAdmin(account)) return true;
    return false;
  }

  livePlayer(managerName, playerName) {
    return this.hub.managers.get(managerName)?.status?.players?.find((p) => p.name === playerName) || null;
  }

  // Proxy'yi şu an kullanan (Offline olmayan) karakter sayısı.
  proxyUses(proxyId, except = null) {
    let uses = 0;
    for (const manager of this.hub.managers.values()) {
      for (const p of manager.status?.players || []) {
        if (p.stage === 'Offline') continue;
        if (except && except.manager === manager.name && except.player === p.name) continue;
        if (this.repo.findLoadedCharacter(manager.name, p.name)?.activeProxyId === proxyId) uses++;
      }
    }
    return uses;
  }

  me(account) {
    return {
      username: account.username,
      role: account.role,
      permissions: this.permissions(account),
      maxPlayers: this.maxPlayers(account),
      players: this.loadedCount(),
      characters: this.repo.characters().length,
    };
  }

  characterView(character) {
    const server = this.repo.findServer(character.serverId);
    const proxy = this.repo.findProxy(character.proxyId);
    const live = character.manager ? this.livePlayer(character.manager, character.name) : null;
    return {
      id: character.id,
      name: character.name,
      gameAccountId: character.gameAccountId || null,
      gameAccountName: character.gameAccountId ? this.repo.findGameAccount(character.gameAccountId)?.account || null : null,
      serverId: character.serverId,
      serverName: server?.name || null,
      serverEnabled: !!server?.enabled,
      proxyId: character.proxyId,
      proxyName: proxy?.name || null,
      manager: character.manager,
      stage: live?.stage || null,
      note: character.note,
      archived: !!character.archived,
      archivedAt: character.archivedAt || null,
      archivedReason: character.archivedReason || '',
      createdAt: character.createdAt,
    };
  }

  // ---------------------------------------------------------------- Komutlar

  allowedCommands(account, commands = []) {
    if (this.isAdmin(account)) return commands;
    return commands
      .filter((c) => ALWAYS_ALLOWED.has(c.name) || (COMMAND_PERMISSION[c.name] && this.can(account, COMMAND_PERMISSION[c.name])))
      .map((c) => ({ ...c, args: (c.args || []).filter((a) => !['proxy', 'host', 'port'].includes(a.name)) }));
  }

  async execute(account, managerName, name, rawArgs) {
    try {
      return await this.executeChecked(account, managerName, name, rawArgs || {});
    } catch (err) {
      if (err instanceof CommandDenied) return { ok: false, error: err.message };
      throw err;
    }
  }

  async executeChecked(account, managerName, name, rawArgs) {
    const admin = this.isAdmin(account);
    const deny = (message) => { throw new CommandDenied(message); };

    if (typeof name !== 'string' || !name) deny('Komut adı gerekli');
    if (!admin && !ALWAYS_ALLOWED.has(name)) {
      const permission = COMMAND_PERMISSION[name];
      if (!permission) deny('Bu komut için yetkiniz yok');
      if (!this.can(account, permission)) deny(`Yetkiniz yok (${PERMISSIONS[permission]})`);
    }

    // Üyeler serbest argüman gönderemez: sunucu adresi ve proxy bilgileri eşleştirmeden doldurulur.
    const args = admin ? { ...rawArgs } : pick(rawArgs, ['name', 'channel', 'hex', 'action', 'args']);
    delete args.characterId;
    delete args.proxyId;

    let character = null;
    if (name === 'player.add') {
      character = this.resolveCharacterToLoad(account, managerName, rawArgs);
      if (character) args.name = character.name;
    }

    const playerName = typeof args.name === 'string' ? args.name.trim() : '';
    if (PLAYER_COMMANDS.has(name) || name === 'player.add') {
      if (!playerName) deny("'name' parametresi gerekli");
      args.name = playerName;
    }
    if (PLAYER_COMMANDS.has(name)) {
      if (!this.owns(account, managerName, playerName)) deny(`Karakter bulunamadı: ${playerName}`);
      character = this.repo.findLoadedCharacter(managerName, playerName);
    }

    let proxyId;
    let sendName = name;
    let sendArgs = args;
    if (name === 'player.login' || name === 'player.game') {
      const isLogin = name === 'player.login';
      let server = null;
      if (character) {
        server = this.repo.findServer(character.serverId);
        if (!server) deny('Karakterin sunucusu bulunamadı');
        if (!server.enabled) deny(`Sunucu devre dışı: ${server.name}`);
        args.host = isLogin ? server.loginHost : server.gameHost;
        args.port = isLogin ? server.loginPort : server.gamePort;
      } else if (!args.host || !args.port) {
        deny('Eşleştirilmiş karakter değil; host ve port girilmeli');
      }

      // Seçilen proxy > karakterin varsayılan proxy'si (Login) / Login'de kullanılan proxy (Game)
      const requested = rawArgs.proxyId === '' ? null : rawArgs.proxyId;
      const fallback = isLogin ? character?.proxyId : character?.activeProxyId;
      proxyId = this.resolveProxyId(account, managerName, playerName, isLogin, requested ?? fallback ?? null);
      if (proxyId) {
        const proxy = this.repo.findProxy(proxyId);
        if (this.warp) {
          try {
            args.proxy = await this.warp.resolveEndpoint(proxy);
          } catch (err) {
            deny(`WARP tüneli başlatılamadı (${proxy.name}): ${err.message}`);
          }
        } else {
          args.proxy = { type: proxy.type, host: proxy.host, port: proxy.port, username: proxy.username, password: proxy.password };
        }
      } else if (!admin) {
        delete args.proxy;
      }

      // Anasayfadan "Login" basıldığında karakterin bağlı oyun hesabı ve sunucu protokolü (WSS/crypto/X3/proxy) ile tam giriş (player.start) başlatılır.
      if (isLogin && character?.gameAccountId && server) {
        const gameAccount = this.repo.findGameAccount(character.gameAccountId);
        if (!gameAccount) deny('Karaktere bağlı oyun hesabı bulunamadı');
        if (!gameAccount.isActive) deny(`Oyun hesabı pasif: ${gameAccount.account}`);
        let protocolResolved;
        try {
          protocolResolved = buildManagerProtocolArgs(server, { pickServiceServer: (t) => this.pickServiceServer(t) });
        } catch (err) {
          deny(err.message);
        }
        sendName = 'player.start';
        sendArgs = {
          name: playerName,
          account: gameAccount.account,
          password: gameAccount.password,
          hwid: gameAccount.hwid || '',
          serverName: gameAccount.serverName || '',
          channelName: gameAccount.channelName || '',
          characterName: gameAccount.characterName || character.name || '',
          ...protocolResolved.args,
        };
        if (args.proxy) sendArgs.proxy = args.proxy;
      } else if (character && !args.port) {
        deny(`${server.name} sunucusunun lobi portu girilmemiş (taranıyor); elle Login için Sunucular sayfasında port girin`);
      }
    }

    const result = await this.hub.sendCommand(managerName, sendName, sendArgs);
    if (!result.ok) return result;

    if (character) {
      if (name === 'player.add') await this.repo.updateCharacter(character.id, { manager: managerName, activeProxyId: null });
      else if (name === 'player.remove') await this.repo.updateCharacter(character.id, { manager: null, activeProxyId: null });
      else if (name === 'player.login') await this.repo.updateCharacter(character.id, { activeProxyId: proxyId || null });
    }

    // Üyeler için süzer; admin için sahip, sunucu ve proxy bilgilerini ekler.
    if (name === 'status' || name === 'player.list') {
      result.data = name === 'status' ? this.filterStatus(account, managerName, result.data) : this.filterPlayers(account, managerName, result.data);
    } else if (name === 'player.details' && result.data) {
      result.data = this.decoratePlayer(account, managerName, result.data);
    }
    return result;
  }

  // player.add: üyeler yalnızca kendilerine eşleştirilmiş bir karakteri yükleyebilir.
  resolveCharacterToLoad(account, managerName, rawArgs) {
    const admin = this.isAdmin(account);
    if (!rawArgs.characterId) {
      if (admin) return null; // admin eşleştirmesiz (manuel) oyuncu ekleyebilir
      throw new CommandDenied('Yüklenecek karakteri seçin');
    }

    const character = this.repo.findCharacter(rawArgs.characterId);
    if (!character || !admin) throw new CommandDenied('Karakter bulunamadı');
    if (character.manager) throw new CommandDenied(`Karakter zaten yüklü: ${character.manager}`);
    if (!character.name || !character.serverId) throw new CommandDenied('Eşleştirmede karakter adı ve sunucu yok; hesapla giriş Test sayfasından yapılır');
    const server = this.repo.findServer(character.serverId);
    if (!server?.enabled) throw new CommandDenied(`Sunucu devre dışı: ${server?.name || '?'}`);
    if (this.repo.findLoadedCharacter(managerName, character.name)) throw new CommandDenied(`Bu Manager'da aynı isimde karakter yüklü: ${character.name}`);

    if (!admin) {
      const limit = this.maxPlayers(account);
      if (this.loadedCount() >= limit) throw new CommandDenied(`Aktif karakter limitinize ulaştınız (${limit})`);
    }
    return character;
  }

  resolveProxyId(account, managerName, playerName, isLogin, proxyId) {
    if (!proxyId) return null;
    if (!this.can(account, 'proxy.use')) {
      // Admin'in karaktere atadığı varsayılan proxy, proxy.use yetkisi olmasa da kullanılır.
      const character = this.repo.findLoadedCharacter(managerName, playerName);
      if (character?.proxyId !== proxyId && character?.activeProxyId !== proxyId) throw new CommandDenied('Proxy seçme yetkiniz yok');
    }
    const proxy = this.repo.findProxy(proxyId);
    if (!proxy) throw new CommandDenied('Proxy bulunamadı');
    if (!proxy.enabled) throw new CommandDenied(`Proxy devre dışı: ${proxy.name}`);

    if (isLogin && proxy.maxUses > 0) {
      const uses = this.proxyUses(proxy.id, { manager: managerName, player: playerName });
      if (uses >= proxy.maxUses) throw new CommandDenied(`Proxy kullanım limiti dolu: ${proxy.name} (${uses}/${proxy.maxUses})`);
    }
    return proxy.id;
  }

  // ---------------------------------------------------------------- Panel mesaj filtreleri

  decoratePlayer(account, managerName, player) {
    const character = this.repo.findLoadedCharacter(managerName, player.name);
    const proxy = character?.activeProxyId ? this.repo.findProxy(character.activeProxyId) : null;
    const out = {
      ...player,
      characterId: character?.id || null,
      serverName: character ? this.repo.findServer(character.serverId)?.name || null : null,
      proxyName: proxy ? proxy.name : null,
    };
    if (!this.isAdmin(account)) {
      // Sunucu ve proxy adresleri üyelere gösterilmez.
      if (out.login) out.login = { ...out.login, host: undefined, port: undefined, proxy: undefined };
      if (out.game) out.game = { ...out.game, host: undefined, port: undefined, proxy: undefined };
    }
    return out;
  }

  filterPlayers(account, managerName, players) {
    if (!Array.isArray(players)) return players;
    return players
      .filter((p) => this.owns(account, managerName, p.name))
      .map((p) => this.decoratePlayer(account, managerName, p));
  }

  filterStatus(account, managerName, status) {
    if (!status) return status;
    return { ...status, players: this.filterPlayers(account, managerName, status.players) };
  }

  canSeeLog(account, managerName, entry) {
    if (this.isAdmin(account)) return true;
    if (!this.can(account, 'logs.view')) return false;
    // Karakter logları "[karakter] ..." biçimindedir.
    const match = /^\[([^\]]+)\]/.exec(entry.message || '');
    return !!match && this.owns(account, managerName, match[1]);
  }

  filterManager(account, manager, withLogs) {
    const admin = this.isAdmin(account);
    const out = {
      name: manager.name,
      online: manager.online,
      connectedAt: manager.connectedAt,
      disconnectedAt: manager.disconnectedAt,
      info: admin ? manager.info : { version: manager.info?.version },
      address: admin ? manager.address : undefined,
      commands: this.allowedCommands(account, manager.commands),
      status: this.filterStatus(account, manager.name, manager.status),
    };
    if (withLogs) out.logs = (manager.logs || []).filter((e) => this.canSeeLog(account, manager.name, e));
    return out;
  }

  // Hub'ın panel'e göndereceği her mesaj buradan geçer; null dönerse gönderilmez.
  filterOutgoing(account, msg) {
    switch (msg.type) {
      case 'snapshot':
        return { ...msg, managers: msg.managers.map((m) => this.filterManager(account, m, true)) };
      case 'manager':
        return { ...msg, manager: this.filterManager(account, msg.manager, false) };
      case 'status':
        return { ...msg, data: this.filterStatus(account, msg.manager, msg.data) };
      case 'log':
        return this.canSeeLog(account, msg.manager, msg.entry) ? msg : null;
      case 'event':
        return this.isAdmin(account) || this.owns(account, msg.manager, msg.data?.name) ? msg : null;
      default:
        return msg;
    }
  }

  // Manager yeniden başlatıldığında veya sürüm yükseltildiğinde karakter bağlılığı (manager) korunur;
  // yalnızca oturumda olmayan karakterlerin geçici activeProxyId bilgisi temizlenir.
  pruneMissingPlayers(managerName, status) {
    if (!Array.isArray(status?.players)) return;
    const present = new Set(status.players.map((p) => p.name));
    for (const character of this.repo.characters()) {
      if (character.manager !== managerName || present.has(character.name) || !character.activeProxyId) continue;
      this.repo.updateCharacter(character.id, { activeProxyId: null })
        .catch((err) => console.error('[db] Karakter güncellenemedi:', err.message));
    }
  }

  // Manager bağlandığında (restart / sürüm yükseltme sonrası) ona bağlı karakterleri otomatik geri yükler.
  async restoreManagerPlayers(managerName) {
    const manager = this.hub.managers.get(managerName);
    if (!manager || !manager.online) return;
    const present = new Set((manager.status?.players || []).map((p) => p.name));
    const assigned = this.repo.characters().filter((c) => !c.archived && c.manager === managerName && c.name && !present.has(c.name));
    if (!assigned.length) return;
    let restored = 0;
    for (const character of assigned) {
      try {
        const res = await this.hub.sendCommand(managerName, 'player.add', { name: character.name });
        if (res?.ok) restored++;
      } catch { /* yoksay */ }
    }
    if (restored > 0) {
      console.log(`[restore] ${managerName}: ${restored}/${assigned.length} bağlı karakter otomatik geri yüklendi`);
    }
  }
}

function pick(obj, keys) {
  const out = {};
  for (const key of keys) if (obj[key] !== undefined) out[key] = obj[key];
  return out;
}

module.exports = { Access, CommandDenied };
