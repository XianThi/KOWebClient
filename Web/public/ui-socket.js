'use strict';

// Panel WebSocket bağlantısı (/ws/ui). Panel ve Karakter tablosu sayfaları kullanır.
// KO.socket({ onMessage, onState }) -> { command(manager, name, args) }
window.KO.socket = function socket({ onMessage, onState }) {
  const pending = new Map();
  let nextReqId = 1;
  let ws = null;

  function connect() {
    const protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
    ws = new WebSocket(`${protocol}//${location.host}/ws/ui`);

    ws.onopen = () => onState?.(true);
    ws.onclose = () => {
      onState?.(false);
      for (const cb of pending.values()) cb({ ok: false, error: 'Panel bağlantısı koptu' });
      pending.clear();
      // Hesapsız panel: giriş yok, bağlantı koparsa yeniden bağlanılır
      setTimeout(connect, 2000);
    };
    ws.onmessage = (event) => {
      let msg;
      try { msg = JSON.parse(event.data); } catch { return; }
      if (msg.type === 'response') {
        const cb = pending.get(msg.reqId);
        if (cb) {
          pending.delete(msg.reqId);
          cb(msg);
        }
        return;
      }
      onMessage?.(msg);
    };
  }

  function command(manager, name, args = {}) {
    return new Promise((resolve) => {
      if (!ws || ws.readyState !== WebSocket.OPEN) {
        resolve({ ok: false, error: 'Panel sunucuya bağlı değil' });
        return;
      }
      const reqId = nextReqId++;
      pending.set(reqId, resolve);
      ws.send(JSON.stringify({ type: 'command', reqId, manager, name, args }));
    });
  }

  function send(message) {
    if (ws && ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify(message));
  }

  connect();
  return { command, send };
};
