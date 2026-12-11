'use strict';

(async () => {
  const { $, escapeHtml, toast, api } = KO;

  const state = {
    me: null,
    socket: null,
    managers: new Map(), // name -> { ...summary, logs: [] }
    selected: null,
    proxies: [],
    characters: [],
  };

  const STORAGE_KEY = 'ko-manager-ui';
  const MAX_LOGS = 1000;

  const isAdmin = () => state.me?.role === 'admin';
  const can = (permission) => isAdmin() || (state.me?.permissions || []).includes(permission);

  // ------------------------------------------------------------ Yardımcılar

  function formatUptime(sec) {
    return KO.formatDuration((Number(sec) || 0) * 1000);
  }

  function formatTime(ms) {
    return new Date(ms).toLocaleTimeString('tr-TR', { hour12: false });
  }

  function loadPrefs() {
    try {
      return JSON.parse(localStorage.getItem(STORAGE_KEY)) || {};
    } catch {
      return {};
    }
  }

  function savePrefs() {
    const prefs = {
      selected: state.selected,
      loginHost: $('loginHost').value,
      loginPort: $('loginPort').value,
      gameHost: $('gameHost').value,
      gamePort: $('gamePort').value,
      proxyId: $('proxySelect').value,
    };
    try { localStorage.setItem(STORAGE_KEY, JSON.stringify(prefs)); } catch { /* yoksay */ }
  }

  // ------------------------------------------------------------ Yetkiye göre arayüz

  function applyPermissions() {
    const manage = can('players.manage');
    $('addPlayerForm').hidden = !manage;
    $('serverBar').hidden = !manage;
    $('manualBar').hidden = !isAdmin();
    $('proxyField').hidden = !can('proxy.use');
    $('logsCard').hidden = !can('logs.view');
    renderUsage();
  }

  function renderUsage() {
    const me = state.me;
    if (!me || isAdmin()) {
      $('playerUsage').textContent = '';
      return;
    }
    $('playerUsage').textContent = `(aktif ${me.players} / ${me.maxPlayers} · toplam ${me.characters} karakter)`;
  }

  async function refreshMe() {
    try {
      state.me = await api('GET', '/api/me');
      applyPermissions();
    } catch { /* api() 401'de yönlendirir */ }
  }

  async function loadCharacters() {
    if (!can('players.manage')) return;
    try {
      state.characters = await api('GET', '/api/characters');
    } catch {
      state.characters = [];
    }
    const available = state.characters.filter((c) => !c.manager);
    const select = $('characterSelect');
    const previous = select.value;
    select.innerHTML = available.length
      ? available.map((c) => `<option value="${escapeHtml(c.id)}" ${c.serverEnabled ? '' : 'disabled'}>${escapeHtml(c.name)} · ${escapeHtml(c.serverName || '?')}${c.serverEnabled ? '' : ' (sunucu kapalı)'}</option>`).join('')
      : '<option value="">Yüklenebilir karakter yok</option>';
    if (available.some((c) => c.id === previous)) select.value = previous;
  }

  async function loadProxies() {
    if (!can('proxy.use')) return;
    try {
      state.proxies = await api('GET', '/api/proxies');
    } catch {
      state.proxies = [];
    }
    const select = $('proxySelect');
    const previous = select.value || loadPrefs().proxyId || '';
    select.innerHTML = '<option value="">Karakterin varsayılanı</option>' + state.proxies.map((p) => {
      const usage = p.maxUses > 0 ? ` (${p.uses}/${p.maxUses})` : p.uses > 0 ? ` (${p.uses})` : '';
      return `<option value="${escapeHtml(p.id)}">${escapeHtml(p.name)} · ${escapeHtml(p.type)}${usage}</option>`;
    }).join('');
    if (state.proxies.some((p) => p.id === previous)) select.value = previous;
  }

  // ------------------------------------------------------------ WebSocket

  function setConnection(online) {
    const el = $('navExtra');
    el.textContent = online ? 'Bağlı' : 'Bağlantı yok';
    el.className = online ? 'conn conn-on' : 'conn conn-off';
  }

  function sendCommand(manager, name, args = {}) {
    return state.socket.command(manager, name, args);
  }

  function handleMessage(msg) {
    switch (msg.type) {
      case 'snapshot':
        state.managers.clear();
        for (const m of msg.managers) state.managers.set(m.name, { ...m, logs: m.logs || [] });
        if (!state.selected || !state.managers.has(state.selected)) {
          state.selected = [...state.managers.keys()][0] || null;
        }
        renderAll();
        break;

      case 'manager': {
        const existing = state.managers.get(msg.manager.name);
        state.managers.set(msg.manager.name, { ...msg.manager, logs: existing ? existing.logs : [] });
        if (!state.selected) state.selected = msg.manager.name;
        renderSidebar();
        if (state.selected === msg.manager.name) renderManager(!existing || commandsChanged(existing, msg.manager));
        break;
      }

      case 'managerRemoved':
        state.managers.delete(msg.manager);
        if (state.selected === msg.manager) state.selected = [...state.managers.keys()][0] || null;
        renderAll();
        break;

      case 'status': {
        const m = state.managers.get(msg.manager);
        if (!m) return;
        m.status = msg.data;
        renderSidebar();
        if (state.selected === msg.manager) {
          renderMeta();
          renderPlayers();
        }
        break;
      }

      case 'log': {
        const m = state.managers.get(msg.manager);
        if (!m) return;
        m.logs.push(msg.entry);
        if (m.logs.length > MAX_LOGS) m.logs.splice(0, m.logs.length - MAX_LOGS);
        if (state.selected === msg.manager) appendLog(msg.entry);
        break;
      }

      case 'accountChanged':
        refreshMe().then(() => { loadProxies(); loadCharacters(); renderAll(); });
        break;

      default:
        break;
    }
  }

  function commandsChanged(a, b) {
    return JSON.stringify(a.commands || []) !== JSON.stringify(b.commands || []);
  }

  // ------------------------------------------------------------ Render

  function renderAll() {
    renderSidebar();
    renderManager(true);
  }

  function renderSidebar() {
    const list = $('managerList');
    const managers = [...state.managers.values()].sort((a, b) => a.name.localeCompare(b.name));
    $('noManagers').hidden = managers.length > 0;

    list.innerHTML = managers.map((m) => {
      const players = m.status && Array.isArray(m.status.players) ? m.status.players.length : 0;
      const where = isAdmin() ? `${escapeHtml(m.info?.machine || m.address || '')} · ` : '';
      const sub = m.online ? `${where}${players} karakter` : 'çevrimdışı';
      return `<li data-name="${escapeHtml(m.name)}" class="${m.name === state.selected ? 'active' : ''}">
        <span class="dot ${m.online ? 'on' : 'off'}"></span>
        <div><div class="m-name">${escapeHtml(m.name)}</div><div class="m-sub">${sub}</div></div>
      </li>`;
    }).join('');
  }

  function selectedManager() {
    return state.selected ? state.managers.get(state.selected) : null;
  }

  function renderManager(rebuildCommands) {
    const m = selectedManager();
    $('emptyState').hidden = !!m;
    $('managerView').hidden = !m;
    if (!m) return;

    $('mName').textContent = m.name;
    $('btnForget').hidden = m.online || !isAdmin();
    renderMeta();
    renderPlayers();
    if (rebuildCommands) renderCommands();
    renderLogs();
  }

  function renderMeta() {
    const m = selectedManager();
    if (!m) return;
    const parts = [];
    parts.push(m.online ? 'Çevrimiçi' : `Çevrimdışı${m.disconnectedAt ? ` (${formatTime(m.disconnectedAt)})` : ''}`);
    if (m.info?.version) parts.push(`v${m.info.version}`);
    if (m.info?.machine) parts.push(m.info.machine);
    if (m.info?.pid) parts.push(`PID ${m.info.pid}`);
    if (m.address) parts.push(m.address);
    if (m.online && m.status) {
      parts.push(`çalışma süresi ${formatUptime(m.status.uptime)}`);
      if (m.status.maxCharacters) parts.push(`kapasite ${m.status.players?.length ?? 0}/${m.status.maxCharacters}`);
    }
    $('mMeta').textContent = parts.join(' · ');
  }

  function endpoint(sock) {
    if (!sock) return '<span class="ep off">-</span>';
    const text = sock.host ? `${escapeHtml(sock.host)}:${escapeHtml(sock.port)}` : (sock.connected ? 'bağlı' : '-');
    const title = sock.proxy ? ` title="${escapeHtml(sock.proxy)}"` : '';
    return `<span class="ep ${sock.connected ? 'on' : 'off'}"${title}>${text}</span>`;
  }

  function renderPlayers() {
    const m = selectedManager();
    const players = (m && m.status && m.status.players) || [];
    const online = !!(m && m.online);
    const manage = online && can('players.manage');
    $('noPlayers').hidden = players.length > 0;

    $('playerRows').innerHTML = players.map((p) => {
      const stage = escapeHtml(p.stage);
      const rx = (p.login?.bytesReceived || 0) + (p.game?.bytesReceived || 0);
      const tx = (p.login?.bytesSent || 0) + (p.game?.bytesSent || 0);
      const actions = manage ? `
          <button class="btn btn-sm" data-action="login" ${p.stage === 'Offline' ? '' : 'disabled'}>Login</button>
          <button class="btn btn-sm" data-action="game" ${p.stage === 'LoginAuthorized' ? '' : 'disabled'}>Game</button>
          <button class="btn btn-sm" data-action="disconnect" ${p.stage !== 'Offline' ? '' : 'disabled'}>Kes</button>
          <button class="btn btn-sm btn-danger" data-action="remove">Kaldır</button>` : '';
      return `<tr data-name="${escapeHtml(p.name)}" data-character="${p.characterId ? '1' : ''}">
        <td>${escapeHtml(p.name)}</td>
        <td>${escapeHtml(p.serverName || '-')}</td>
        <td><span class="stage stage-${stage}">${stage}</span></td>
        <td>${endpoint(p.login)}</td>
        <td>${endpoint(p.game)}</td>
        <td class="muted">${escapeHtml(p.proxyName || '-')}</td>
        <td class="num">${KO.formatBytes(rx)} / ${KO.formatBytes(tx)}</td>
        <td class="actions">${actions}</td>
      </tr>`;
    }).join('');
  }

  function renderCommands() {
    const m = selectedManager();
    const select = $('commandSelect');
    const previous = select.value;
    const commands = (m && m.commands) || [];
    $('commandCard').hidden = commands.length === 0;
    select.innerHTML = commands.map((c) => `<option value="${escapeHtml(c.name)}">${escapeHtml(c.name)}</option>`).join('');
    if (commands.some((c) => c.name === previous)) select.value = previous;
    renderCommandArgs();
  }

  function renderCommandArgs() {
    const m = selectedManager();
    const command = ((m && m.commands) || []).find((c) => c.name === $('commandSelect').value);
    $('commandDesc').textContent = command ? command.description : '';
    $('commandArgs').innerHTML = (command ? command.args : []).map((a) => `
      <label for="arg-${escapeHtml(a.name)}">${escapeHtml(a.name)}${a.required ? ' *' : ''}</label>
      <input id="arg-${escapeHtml(a.name)}" data-arg="${escapeHtml(a.name)}" data-type="${escapeHtml(a.type)}" placeholder="${escapeHtml(a.hint || '')}">
    `).join('');
  }

  function logLine(entry) {
    const div = document.createElement('div');
    div.className = `log-line log-${entry.level}`;
    div.innerHTML = `<span class="log-time">${formatTime(entry.time)}</span>${escapeHtml(entry.message)}`;
    return div;
  }

  function logMatches(entry) {
    const filter = $('logFilter').value.trim().toLowerCase();
    return !filter || entry.message.toLowerCase().includes(filter);
  }

  function renderLogs() {
    const m = selectedManager();
    const box = $('logs');
    box.innerHTML = '';
    if (!m) return;
    const fragment = document.createDocumentFragment();
    for (const entry of m.logs) if (logMatches(entry)) fragment.appendChild(logLine(entry));
    box.appendChild(fragment);
    box.scrollTop = box.scrollHeight;
  }

  function appendLog(entry) {
    if (!logMatches(entry)) return;
    const box = $('logs');
    const atBottom = box.scrollHeight - box.scrollTop - box.clientHeight < 30;
    box.appendChild(logLine(entry));
    while (box.childElementCount > MAX_LOGS) box.firstElementChild.remove();
    if (atBottom) box.scrollTop = box.scrollHeight;
  }

  // ------------------------------------------------------------ Olaylar

  async function runAndReport(name, args, successText) {
    const result = await sendCommand(state.selected, name, args);
    if (result.ok) {
      if (successText) toast(successText);
    } else {
      toast(result.error || 'Komut başarısız', true);
    }
    return result;
  }

  $('managerList').addEventListener('click', (e) => {
    const li = e.target.closest('li[data-name]');
    if (!li) return;
    state.selected = li.dataset.name;
    savePrefs();
    renderAll();
  });

  $('btnForget').addEventListener('click', () => {
    if (state.selected) state.socket.send({ type: 'forget', manager: state.selected });
  });

  $('addPlayerForm').addEventListener('submit', async (e) => {
    e.preventDefault();
    const characterId = $('characterSelect').value;
    if (!characterId) return;
    const result = await runAndReport('player.add', { characterId }, 'Karakter yüklendi');
    if (result.ok) {
      refreshMe();
      loadCharacters();
    }
  });

  $('btnManualAdd').addEventListener('click', async () => {
    const name = $('manualName').value.trim();
    if (!name) return toast('Oyuncu adı girin', true);
    const result = await runAndReport('player.add', { name }, `${name} eklendi`);
    if (result.ok) $('manualName').value = '';
  });

  $('playerRows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const row = button.closest('tr');
    const name = row.dataset.name;
    const mapped = row.dataset.character === '1';
    const proxyId = can('proxy.use') ? $('proxySelect').value || undefined : undefined;

    // Eşleştirilmiş karakterlerde adres sunucudan gelir; eşleştirmesiz (manuel) oyuncularda admin girer.
    const endpointArgs = (kind) => {
      if (mapped) return {};
      const host = $(`${kind}Host`).value.trim();
      const port = $(`${kind}Port`).value.trim();
      if (!host || !port) throw new Error(`${kind === 'login' ? 'Login' : 'Game'} IP ve port girin (manuel oyuncu)`);
      return { host, port: Number(port) };
    };

    try {
      switch (button.dataset.action) {
        case 'login':
          await runAndReport('player.login', { name, proxyId, ...endpointArgs('login') });
          loadProxies();
          break;
        case 'game':
          // Proxy seçilmezse Login'de kullanılan proxy ile bağlanılır.
          await runAndReport('player.game', { name, proxyId, ...endpointArgs('game') });
          break;
        case 'disconnect':
          await runAndReport('player.disconnect', { name });
          loadProxies();
          break;
        case 'remove':
          if (await KO.confirm(`${name} Manager'dan kaldırılsın mı? Karakter eşleştirmesi silinmez.`, { title: 'Karakteri kaldır', confirmText: 'Kaldır', danger: true })) {
            const result = await runAndReport('player.remove', { name }, `${name} kaldırıldı`);
            if (result.ok) {
              refreshMe();
              loadCharacters();
            }
          }
          break;
        default:
          break;
      }
    } catch (err) {
      toast(err.message, true);
    }
  });

  $('commandSelect').addEventListener('change', renderCommandArgs);

  $('commandForm').addEventListener('submit', async (e) => {
    e.preventDefault();
    const name = $('commandSelect').value;
    if (!name) return;

    let args = {};
    const jsonText = $('commandJson').value.trim();
    if (jsonText) {
      try {
        args = JSON.parse(jsonText);
      } catch (err) {
        toast(`JSON hatalı: ${err.message}`, true);
        return;
      }
    } else {
      for (const input of $('commandArgs').querySelectorAll('input[data-arg]')) {
        const value = input.value.trim();
        if (value === '') continue;
        if (input.dataset.type === 'number') args[input.dataset.arg] = Number(value);
        else if (input.dataset.type === 'object') {
          try {
            args[input.dataset.arg] = JSON.parse(value);
          } catch {
            toast(`${input.dataset.arg} geçerli JSON olmalı`, true);
            return;
          }
        } else args[input.dataset.arg] = value;
      }
    }

    const out = $('commandResult');
    out.className = 'result';
    out.textContent = '...';
    const result = await sendCommand(state.selected, name, args);
    out.className = result.ok ? 'result' : 'result err';
    out.textContent = result.ok ? JSON.stringify(result.data, null, 2) : result.error;
  });

  $('logFilter').addEventListener('input', renderLogs);
  $('btnClearLogs').addEventListener('click', () => {
    const m = selectedManager();
    if (m) m.logs = [];
    renderLogs();
  });

  for (const id of ['loginHost', 'loginPort', 'gameHost', 'gamePort', 'proxySelect']) $(id).addEventListener('change', savePrefs);

  // ------------------------------------------------------------ Başlat

  state.me = await KO.init('panel');
  const prefs = loadPrefs();
  state.selected = prefs.selected || null;
  $('loginHost').value = prefs.loginHost || '127.0.0.1';
  $('loginPort').value = prefs.loginPort || '';
  $('gameHost').value = prefs.gameHost || '127.0.0.1';
  $('gamePort').value = prefs.gamePort || '';

  applyPermissions();
  await Promise.all([loadProxies(), loadCharacters()]);
  state.socket = KO.socket({ onMessage: handleMessage, onState: setConnection });
})();
