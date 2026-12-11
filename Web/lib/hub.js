'use strict';

// Manager (C++) bağlantıları ile panel (tarayıcı) bağlantıları arasındaki köprü.
// Manager'lar isimleriyle tutulur; aynı isimle yeniden bağlanan Manager eski kaydı devralır.
// Panel'e giden her mesaj, bağlı hesabın yetkisine göre `access.filterOutgoing` ile süzülür.

const HEARTBEAT_MS = 15000;

class Hub {
  constructor({ commandTimeoutMs = 15000, logHistory = 500 } = {}) {
    this.commandTimeoutMs = commandTimeoutMs;
    this.logHistory = logHistory;
    this.managers = new Map(); // name -> manager
    this.uis = new Set();      // { ws, getAccount }
    this.pending = new Map();  // command id -> { resolve, timer, manager }
    this.nextCommandId = 1;
    this.connectHooks = []; // Manager bağlanınca çağrılır (ör. geçilmez alanları gönder)
    this.statusHooks = [];  // Manager status gelince çağrılır (otomasyon, filo, şablon yürütücüsü)
    this.access = null;        // server.js tarafından atanır
    this.isManagerPiped = null; // server.js tarafından atanır; true ise stdout zaten CLI'ye akıyordur

    this.heartbeat = setInterval(() => this.checkAlive(), HEARTBEAT_MS);
  }

  // ---------------------------------------------------------------- Manager

  addManager(ws, { name, address }) {
    name = (name || '').trim() || `Manager@${address}`;

    let manager = this.managers.get(name);
    if (manager && manager.ws) {
      // Aynı isimle yeni bağlantı geldi: eskisini kapat.
      const old = manager.ws;
      manager.ws = null;
      old.terminate();
    }
    if (!manager) {
      manager = { name, logs: [], commands: [], info: {}, status: null };
      this.managers.set(name, manager);
    }

    Object.assign(manager, {
      ws,
      address,
      online: true,
      connectedAt: Date.now(),
      lastSeen: Date.now(),
    });
    ws.isAlive = true;

    ws.on('pong', () => { ws.isAlive = true; manager.lastSeen = Date.now(); });
    ws.on('message', (data) => {
      manager.lastSeen = Date.now();
      this.onManagerMessage(manager, data);
    });
    ws.on('close', () => {
      if (manager.ws !== ws) return; // yerine yenisi geldi
      manager.ws = null;
      manager.online = false;
      manager.disconnectedAt = Date.now();
      this.failPending(manager.name, 'Manager bağlantısı koptu');
      this.pushLog(manager, { level: 'warning', message: 'Manager bağlantısı koptu', time: Date.now(), source: 'web' });
      this.broadcastManager(manager);
    });
    ws.on('error', () => {});

    this.pushLog(manager, { level: 'info', message: `Manager bağlandı (${address})`, time: Date.now(), source: 'web' });
    this.broadcastManager(manager);
    console.log(`[hub] Manager bağlandı: ${name} (${address})`);
    for (const hook of this.connectHooks) setTimeout(() => { Promise.resolve(hook(name)).catch(() => {}); }, 500);
  }

  onManagerMessage(manager, data) {
    let msg;
    try {
      msg = JSON.parse(data.toString());
    } catch {
      return;
    }

    switch (msg.type) {
      case 'hello':
        manager.info = { version: msg.version, pid: msg.pid, machine: msg.machine };
        manager.commands = Array.isArray(msg.commands) ? msg.commands : [];
        this.broadcastManager(manager);
        break;

      case 'status':
        manager.status = msg.data || null;
        this.access?.pruneMissingPlayers(manager.name, manager.status);
        this.onStatus?.(manager.name, manager.status);
        for (const hook of this.statusHooks) {
          try { hook(manager.name, manager.status); } catch { /* izleyici hatası hub'ı etkilemez */ }
        }
        this.broadcast({ type: 'status', manager: manager.name, data: manager.status });
        break;

      case 'event': {
        const entry = { level: 'event', message: describeEvent(msg), time: Date.now(), source: 'event' };
        this.pushLog(manager, entry);
        this.broadcast({ type: 'event', manager: manager.name, event: msg.event, data: msg.data });
        break;
      }

      case 'log': {
        const message = String(msg.message ?? '');
        this.pushLog(manager, { level: msg.level || 'info', message, time: msg.time || Date.now(), source: 'manager' });
        // Stdout pipe'ı yoksa (ör. sahiplenilmiş veya harici Manager) WebSocket logunu sunucu konsoluna da yaz
        if (!this.isManagerPiped?.(manager.name))
          console.log(`[${manager.name}] ${msg.level && msg.level !== 'info' ? `(${msg.level}) ` : ''}${message}`);
        break;
      }

      case 'response': {
        const pending = this.pending.get(msg.id);
        if (!pending) return;
        clearTimeout(pending.timer);
        this.pending.delete(msg.id);
        pending.resolve({ ok: !!msg.ok, data: msg.data, error: msg.error });
        break;
      }

      default:
        break;
    }
  }

  // Yetki kontrolü yapmaz; çağıran taraf (access) kontrol etmelidir.
  sendCommand(managerName, name, args = {}) {
    const manager = this.managers.get(managerName);
    if (!manager || !manager.ws || manager.ws.readyState !== manager.ws.OPEN) {
      return Promise.resolve({ ok: false, error: `Manager çevrimdışı: ${managerName}` });
    }

    const id = this.nextCommandId++;
    return new Promise((resolve) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        resolve({ ok: false, error: 'Komut zaman aşımına uğradı' });
      }, this.commandTimeoutMs);

      this.pending.set(id, { resolve, timer, manager: managerName });
      manager.ws.send(JSON.stringify({ type: 'command', id, name, args: args || {} }));
    });
  }

  failPending(managerName, error) {
    for (const [id, pending] of this.pending) {
      if (pending.manager !== managerName) continue;
      clearTimeout(pending.timer);
      this.pending.delete(id);
      pending.resolve({ ok: false, error });
    }
  }

  forgetManager(name) {
    const manager = this.managers.get(name);
    if (!manager || manager.online) return false;
    this.managers.delete(name);
    this.broadcast({ type: 'managerRemoved', manager: name });
    return true;
  }

  pushLog(manager, entry) {
    manager.logs.push(entry);
    if (manager.logs.length > this.logHistory) manager.logs.splice(0, manager.logs.length - this.logHistory);
    this.broadcast({ type: 'log', manager: manager.name, entry });
  }

  // Ham (süzülmemiş) Manager bilgisi; panel'e gitmeden önce access tarafından süzülür.
  summary(manager) {
    return {
      name: manager.name,
      online: manager.online,
      address: manager.address,
      connectedAt: manager.connectedAt,
      disconnectedAt: manager.disconnectedAt,
      info: manager.info,
      commands: manager.commands,
      status: manager.status,
      logs: manager.logs,
    };
  }

  listManagers(account) {
    return [...this.managers.values()].map((m) => this.access.filterManager(account, this.summary(m), false));
  }

  // ---------------------------------------------------------------- Panel (UI)

  // getAccount: oturum hâlâ geçerliyse güncel hesap nesnesini, değilse null döner.
  addUi(ws, getAccount) {
    const ui = { ws, getAccount };
    ws.isAlive = true;
    this.uis.add(ui);

    ws.on('pong', () => { ws.isAlive = true; });
    ws.on('close', () => this.uis.delete(ui));
    ws.on('error', () => {});
    ws.on('message', (data) => this.onUiMessage(ui, data));

    const managers = [...this.managers.values()].map((m) => this.summary(m));
    this.sendToUi(ui, { type: 'snapshot', managers });
  }

  async onUiMessage(ui, data) {
    const account = ui.getAccount();
    if (!account) {
      ui.ws.close(4001, 'Oturum sona erdi');
      return;
    }

    let msg;
    try {
      msg = JSON.parse(data.toString());
    } catch {
      return;
    }

    if (msg.type === 'command') {
      let result;
      try {
        result = await this.access.execute(account, msg.manager, msg.name, msg.args);
      } catch (err) {
        console.error('[hub] Komut hatası:', err);
        result = { ok: false, error: 'Sunucu hatası' };
      }
      send(ui.ws, { type: 'response', reqId: msg.reqId, manager: msg.manager, name: msg.name, ...result });
    } else if (msg.type === 'forget' && this.access.isAdmin(account)) {
      this.forgetManager(msg.manager);
    }
  }

  sendToUi(ui, message) {
    const account = ui.getAccount();
    if (!account) {
      ui.ws.close(4001, 'Oturum sona erdi');
      return;
    }
    const filtered = this.access.filterOutgoing(account, message);
    if (filtered) send(ui.ws, filtered);
  }

  broadcastManager(manager) {
    this.broadcast({ type: 'manager', manager: this.summary(manager) });
  }

  broadcast(message) {
    for (const ui of this.uis) {
      if (ui.ws.readyState === ui.ws.OPEN) this.sendToUi(ui, message);
    }
  }

  // Hesabın yetkisi değiştiğinde açık panellerine güncel görünümü yeniden gönderir.
  refreshAccount(accountId) {
    for (const ui of this.uis) {
      const account = ui.getAccount();
      if (!account) {
        ui.ws.close(4001, 'Oturum sona erdi');
        continue;
      }
      if (account.id === accountId) {
        this.sendToUi(ui, { type: 'snapshot', managers: [...this.managers.values()].map((m) => this.summary(m)) });
        send(ui.ws, { type: 'accountChanged' });
      }
    }
  }

  // ---------------------------------------------------------------- Heartbeat

  checkAlive() {
    const sockets = [...this.uis].map((ui) => ui.ws);
    for (const manager of this.managers.values()) if (manager.ws) sockets.push(manager.ws);

    for (const ws of sockets) {
      if (!ws.isAlive) {
        ws.terminate();
        continue;
      }
      ws.isAlive = false;
      try { ws.ping(); } catch { /* yoksay */ }
    }

    // Süresi dolan / iptal edilen oturumların panelleri kapatılır.
    for (const ui of this.uis) if (!ui.getAccount()) ui.ws.close(4001, 'Oturum sona erdi');
  }

  close() {
    clearInterval(this.heartbeat);
  }
}

function describeEvent(msg) {
  const d = msg.data || {};
  if (msg.event === 'player.stage') return `[${d.name}] ${d.from} -> ${d.to}`;
  return `${msg.event} ${JSON.stringify(d)}`;
}

function send(ws, message) {
  if (ws.readyState === ws.OPEN) ws.send(JSON.stringify(message));
}

module.exports = Hub;
