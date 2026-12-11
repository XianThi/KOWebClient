'use strict';

(async () => {
  const { $, escapeHtml, api, toast } = KO;

  const SERVICE_TYPES = { x3: 'X3 Server', captcha: 'Captcha' };
  const SERVICE_DEFAULT_PORTS = { x3: 49000, captcha: 3000 };

  let profiles = [];
  let gameServers = [];
  let serviceServers = [];

  const profileById = (id) => profiles.find((p) => p.id === id) || profiles[0];

  function protocolLabel(id) {
    if (id === 'ko_1298') return 'KO 1298';
    if (id === 'usko_modern') return 'USKO Modern';
    return id || 'USKO Modern';
  }

  function cryptoLabel(cfg) {
    const g = cfg?.crypto?.game;
    if (g === 'jvcryption') return 'JvCryption';
    if (g === 'aes_2b') return 'AES-CBC';
    return 'Plain';
  }

  function formatProbeSummary(data) {
    const lines = [];
    lines.push(`Manager: ${data.manager || '-'}`);
    if (data.login) {
      const l = data.login;
      lines.push(`LOGIN (${l.host}:${l.port}): ${l.ok ? 'OK' : 'HATA'} · ${l.elapsedMs ?? '-'} ms`);
      if (l.detail) lines.push(`  Detay: ${l.detail}`);
      if (Array.isArray(l.servers) && l.servers.length) {
        lines.push(`  Sunucular (${l.servers.length}):`);
        for (const s of l.servers) lines.push(`    - ${s.name} (${s.ip}) · ${s.population} oyuncu`);
      }
      if (l.error) lines.push(`  Hata: ${l.error}`);
    }
    if (data.game) {
      const g = data.game;
      lines.push(`GAME (${g.host || '-'}:${g.port || '-'}): ${g.ok ? 'OK' : g.skipped ? 'ATLANDI' : 'HATA'}${g.elapsedMs != null ? ` · ${g.elapsedMs} ms` : ''}`);
      if (g.serverVersion !== undefined && g.serverVersion !== null) lines.push(`  Sunucu Sürümü: ${g.serverVersion}`);
      if (g.crypto) lines.push(`  Kripto: ${g.crypto}`);
      if (g.publicKeyHex) lines.push(`  Public Key: ${g.publicKeyHex}`);
      if (g.detail) lines.push(`  Detay: ${g.detail}`);
      if (g.error) lines.push(`  Hata: ${g.error}`);
    }
    return lines.join('\n');
  }

  // ---------------------------------------------------------------- Oyun Sunucuları

  function renderGameServers() {
    $('gameServerRows').innerHTML = gameServers.map((s) => {
      const cfg = s.config || {};
      const mods = cfg.modules || {};
      const badges = [];
      badges.push(`<span class="badge">${escapeHtml(cryptoLabel(cfg))}</span>`);
      if (cfg.transport?.mode && cfg.transport.mode !== 'tcp') {
        badges.push(`<span class="badge badge-ok">${cfg.transport.mode === 'ws_resume_v1' ? 'WSS v1' : 'WSS'}</span>`);
      }
      if (mods.x3?.enabled) badges.push('<span class="badge badge-accent">X3</span>');
      if (mods.captcha?.enabled) badges.push('<span class="badge badge-warn">Captcha</span>');
      if (mods.otp?.enabled) badges.push('<span class="badge">OTP</span>');
      if (cfg.clientVersion) badges.push(`<span class="badge">v${escapeHtml(cfg.clientVersion)}</span>`);

      const loginEp = `${s.loginHost}:${s.loginPort || 'tara'}`;
      const gameEp = cfg.gameHostMode === 'fixed'
        ? `${s.gameHost}:${s.gamePort}`
        : `${s.gameHost ? `${s.gameHost}:` : '(lobi):'}${s.gamePort}`;
      const wsHint = cfg.transport?.mode && cfg.transport.mode !== 'tcp' && cfg.transport.wsBaseUrl
        ? `<div class="muted">${escapeHtml(cfg.transport.wsBaseUrl)}</div>`
        : '';

      return `
        <tr data-id="${escapeHtml(s.id)}">
          <td>
            <strong class="text-gold">${escapeHtml(s.name)}</strong>
            ${s.note ? `<div class="muted small">${escapeHtml(s.note)}</div>` : ''}
            ${s.characters ? `<div class="muted small">${s.characters} karakter (${s.loaded} yüklü)</div>` : ''}
          </td>
          <td><span class="badge ${cfg.protocol === 'ko_1298' ? 'badge-ok' : 'badge-accent'}">${escapeHtml(protocolLabel(cfg.protocol))}</span></td>
          <td class="ep small">
            <div>L: ${escapeHtml(loginEp)}</div>
            <div class="muted">G: ${escapeHtml(gameEp)}</div>
            ${wsHint}
          </td>
          <td><div class="badges">${badges.join('')}</div></td>
          <td>${s.enabled ? '<span class="badge badge-ok">Aktif</span>' : '<span class="badge">Pasif</span>'}</td>
          <td class="actions">
            <button class="btn btn-sm" data-action="probe">Test</button>
            <button class="btn btn-sm" data-action="edit">Düzenle</button>
            <button class="btn btn-sm" data-action="toggle">${s.enabled ? 'Pasifleştir' : 'Aktifleştir'}</button>
            <button class="btn btn-sm btn-danger" data-action="delete">Sil</button>
          </td>
        </tr>`;
    }).join('') || '<tr><td colspan="6" class="muted">Henüz oyun sunucusu eklenmedi.</td></tr>';
  }

  function applyPresetToForm(form, preset, applyPorts = false) {
    const d = preset.defaults;
    form.querySelector('[data-profile-desc]').textContent = preset.description || '';
    form.clientVersion.value = d.clientVersion ?? 0;
    form.gameHostMode.value = d.gameHostMode || 'from_lobby';
    form.transportMode.value = d.transport?.mode || 'tcp';
    form.wsBaseUrl.value = d.transport?.wsBaseUrl || '';
    form.wsOrigin.value = d.transport?.wsOrigin || '';
    form.cryptoLobby.value = d.crypto.lobby;
    form.cryptoGame.value = d.crypto.game;
    form.privateKeyHex.value = d.crypto.privateKeyHex || '';
    form.publicKeyHex.value = d.crypto.publicKeyHex || '';
    form.compressHeader.value = String(d.crypto.compressHeader || 12);
    form.passwordMode.value = d.auth.passwordMode;
    form.autoKickOnline.checked = !!d.auth.autoKickOnline;
    form.x3Enabled.checked = !!d.modules.x3.enabled;
    form.x3Source.value = d.modules.x3.source || 'pool';
    form.x3Host.value = d.modules.x3.host || '';
    form.x3Port.value = d.modules.x3.port || 49000;
    form.x3Version.value = d.modules.x3.version || 1;
    form.captchaEnabled.checked = !!d.modules.captcha.enabled;
    form.captchaSource.value = d.modules.captcha.source || 'pool';
    form.captchaHost.value = d.modules.captcha.host || '';
    form.captchaPort.value = d.modules.captcha.port || 3000;
    form.otpEnabled.checked = !!d.modules.otp.enabled;
    if (applyPorts && preset.defaultPorts) {
      form.loginPort.value = preset.defaultPorts.loginPort;
      form.gamePort.value = preset.defaultPorts.gamePort;
    }
  }

  function readGameServerForm(form) {
    return {
      name: form.name.value.trim(),
      loginHost: form.loginHost.value.trim(),
      loginPort: form.loginPort.value === '' ? 0 : Number(form.loginPort.value),
      gameHost: form.gameHost.value.trim(),
      gamePort: Number(form.gamePort.value),
      enabled: form.enabled.checked,
      note: form.note.value,
      config: {
        protocol: form.protocol.value,
        clientVersion: Number(form.clientVersion.value || 0),
        gameHostMode: form.gameHostMode.value,
        transport: {
          mode: form.transportMode.value,
          wsBaseUrl: form.wsBaseUrl.value.trim(),
          wsOrigin: form.wsOrigin.value.trim(),
        },
        crypto: {
          lobby: form.cryptoLobby.value,
          game: form.cryptoGame.value,
          privateKeyHex: form.privateKeyHex.value.trim(),
          publicKeyHex: form.publicKeyHex.value.trim(),
          compressHeader: Number(form.compressHeader.value),
        },
        auth: {
          passwordMode: form.passwordMode.value,
          autoKickOnline: form.autoKickOnline.checked,
        },
        modules: {
          x3: {
            enabled: form.x3Enabled.checked,
            source: form.x3Source.value,
            host: form.x3Host.value.trim(),
            port: Number(form.x3Port.value || 49000),
            version: Number(form.x3Version.value || 1),
          },
          captcha: {
            enabled: form.captchaEnabled.checked,
            source: form.captchaSource.value,
            host: form.captchaHost.value.trim(),
            port: Number(form.captchaPort.value || 3000),
          },
          otp: {
            enabled: form.otpEnabled.checked,
          },
        },
      },
    };
  }

  function syncFormVisibility(form) {
    const fixedGame = form.gameHostMode.value === 'fixed';
    form.gameHost.required = fixedGame;
    form.querySelector('[data-game-host-hint]').textContent = fixedGame ? '(zorunlu)' : '(opsiyonel)';

    const isWs = form.transportMode.value !== 'tcp';
    form.wsBaseUrl.required = isWs;
    form.querySelectorAll('[data-ws-params]').forEach((el) => { el.hidden = !isWs; });

    const isJv = form.cryptoGame.value === 'jvcryption';
    form.querySelector('[data-jv-keys]').hidden = !isJv;

    const x3On = form.x3Enabled.checked;
    form.querySelector('[data-x3-params]').hidden = !x3On;
    const x3Custom = x3On && form.x3Source.value === 'custom';
    form.querySelectorAll('[data-x3-custom]').forEach((el) => { el.hidden = !x3Custom; });

    const capOn = form.captchaEnabled.checked;
    form.querySelector('[data-captcha-params]').hidden = !capOn;
    const capCustom = capOn && form.captchaSource.value === 'custom';
    form.querySelectorAll('[data-captcha-custom]').forEach((el) => { el.hidden = !capCustom; });
  }

  function openGameServerModal(server) {
    return KO.modal({
      title: server ? `Oyun sunucusu · ${server.name}` : 'Yeni oyun sunucusu',
      template: 'gameServerFormTpl',
      wide: true,
      onOpen(form) {
        form.protocol.innerHTML = profiles.map((p) => `<option value="${escapeHtml(p.id)}">${escapeHtml(p.label)}</option>`).join('');

        if (server) {
          const cfg = server.config || profileById('usko_modern').defaults;
          form.name.value = server.name || '';
          form.protocol.value = cfg.protocol || 'usko_modern';
          form.querySelector('[data-profile-desc]').textContent = profileById(form.protocol.value)?.description || '';
          form.loginHost.value = server.loginHost || '';
          form.loginPort.value = server.loginPort ?? 0;
          form.clientVersion.value = cfg.clientVersion ?? 0;
          form.gameHostMode.value = cfg.gameHostMode || 'from_lobby';
          form.gameHost.value = server.gameHost || '';
          form.gamePort.value = server.gamePort || 15001;
          form.transportMode.value = cfg.transport?.mode || 'tcp';
          form.wsBaseUrl.value = cfg.transport?.wsBaseUrl || '';
          form.wsOrigin.value = cfg.transport?.wsOrigin || '';
          form.cryptoLobby.value = cfg.crypto?.lobby || 'aes_f2';
          form.cryptoGame.value = cfg.crypto?.game || 'aes_2b';
          form.privateKeyHex.value = cfg.crypto?.privateKeyHex || '';
          form.publicKeyHex.value = cfg.crypto?.publicKeyHex || '';
          form.compressHeader.value = String(cfg.crypto?.compressHeader || 12);
          form.passwordMode.value = cfg.auth?.passwordMode || 'pw_token';
          form.autoKickOnline.checked = !!cfg.auth?.autoKickOnline;
          form.x3Enabled.checked = !!cfg.modules?.x3?.enabled;
          form.x3Source.value = cfg.modules?.x3?.source || 'pool';
          form.x3Host.value = cfg.modules?.x3?.host || '';
          form.x3Port.value = cfg.modules?.x3?.port || 49000;
          form.x3Version.value = cfg.modules?.x3?.version || 1;
          form.captchaEnabled.checked = !!cfg.modules?.captcha?.enabled;
          form.captchaSource.value = cfg.modules?.captcha?.source || 'pool';
          form.captchaHost.value = cfg.modules?.captcha?.host || '';
          form.captchaPort.value = cfg.modules?.captcha?.port || 3000;
          form.otpEnabled.checked = !!cfg.modules?.otp?.enabled;
          form.enabled.checked = !!server.enabled;
          form.note.value = server.note || '';
        } else {
          const initial = profileById('ko_1298') || profiles[0];
          form.protocol.value = initial.id;
          applyPresetToForm(form, initial, true);
          form.enabled.checked = true;
        }

        syncFormVisibility(form);

        form.protocol.addEventListener('change', () => {
          const preset = profileById(form.protocol.value);
          if (preset) applyPresetToForm(form, preset, !server);
          syncFormVisibility(form);
        });
        for (const el of [form.gameHostMode, form.transportMode, form.cryptoGame, form.x3Enabled, form.x3Source, form.captchaEnabled, form.captchaSource]) {
          el.addEventListener('change', () => syncFormVisibility(form));
        }

        const probeBtn = form.querySelector('[data-btn-probe]');
        const probeBox = form.querySelector('[data-probe-box]');
        probeBtn.addEventListener('click', async () => {
          probeBtn.disabled = true;
          probeBtn.textContent = 'Test ediliyor...';
          probeBox.hidden = false;
          probeBox.className = 'probe-out';
          probeBox.textContent = 'Manager üzerinden bağlantı testi yapılıyor...';
          try {
            const payload = readGameServerForm(form);
            const result = await api('POST', '/api/admin/servers/probe', payload);
            const ok = !!(result.login?.ok && (!result.game || result.game.ok || result.game.skipped));
            probeBox.className = `probe-out ${ok ? 'probe-ok' : 'probe-err'}`;
            probeBox.textContent = formatProbeSummary(result);
          } catch (err) {
            probeBox.className = 'probe-out probe-err';
            probeBox.textContent = `Test hatası: ${err.message}`;
          } finally {
            probeBtn.disabled = false;
            probeBtn.textContent = 'Test bağlantısı at';
          }
        });
      },
      async onSubmit(form) {
        const body = readGameServerForm(form);
        if (server) await api('PUT', `/api/admin/servers/${server.id}`, body);
        else await api('POST', '/api/admin/servers', body);
        toast('Oyun sunucusu kaydedildi');
      },
    }).then((r) => (r === null ? null : loadAll()));
  }

  async function probeGameServer(server) {
    toast(`${server.name} için test bağlantısı başlatıldı...`);
    try {
      const result = await api('POST', `/api/admin/servers/${server.id}/probe`, {});
      const ok = !!(result.login?.ok && (!result.game || result.game.ok || result.game.skipped));
      await KO.alert(`Test sonucu · ${server.name}`,
        `<pre class="probe-out ${ok ? 'probe-ok' : 'probe-err'}">${escapeHtml(formatProbeSummary(result))}</pre>`);
    } catch (err) {
      toast(err.message, true);
    }
  }

  // ---------------------------------------------------------------- Yardımcı Servisler (X3 / Captcha)

  function renderServiceServers() {
    const filter = $('serviceFilter').value;
    const list = serviceServers.filter((s) => !filter || s.type === filter);
    $('serviceServerRows').innerHTML = list.map((s) => `
      <tr data-id="${escapeHtml(s.id)}">
        <td><span class="badge ${s.type === 'x3' ? 'badge-accent' : 'badge-warn'}">${escapeHtml(SERVICE_TYPES[s.type] || s.type)}</span></td>
        <td class="ep">${escapeHtml(s.host)}:${s.port}</td>
        <td class="small">${escapeHtml(s.note) || '<span class="muted">-</span>'}</td>
        <td>${s.enabled ? '<span class="badge badge-ok">Aktif</span>' : '<span class="badge">Pasif</span>'}</td>
        <td class="actions">${String(s.id).startsWith('static-')
          ? '<span class="muted small">Sabit (service-servers.json)</span>'
          : `<button class="btn btn-sm" data-action="edit">Düzenle</button>
             <button class="btn btn-sm" data-action="toggle">${s.enabled ? 'Pasifleştir' : 'Aktifleştir'}</button>
             <button class="btn btn-sm btn-danger" data-action="delete">Sil</button>`}
        </td>
      </tr>`).join('')
      || `<tr><td colspan="5" class="muted">${serviceServers.length ? 'Bu türde servis yok.' : 'Henüz yardımcı servis eklenmedi.'}</td></tr>`;
  }

  function openServiceServerModal(server) {
    return KO.modal({
      title: server ? `Yardımcı servis · ${SERVICE_TYPES[server.type]} ${server.host}:${server.port}` : 'Yeni yardımcı servis',
      template: 'serviceFormTpl',
      onOpen(form) {
        const hint = form.querySelector('[data-port-hint]');
        const updateHint = () => { hint.textContent = `Varsayılan port: ${SERVICE_DEFAULT_PORTS[form.type.value]}`; };
        form.type.value = server?.type || $('serviceFilter').value || 'x3';
        form.host.value = server?.host || '';
        form.port.value = server?.port || SERVICE_DEFAULT_PORTS[form.type.value];
        form.enabled.checked = server ? server.enabled : true;
        form.note.value = server?.note || '';
        updateHint();
        form.type.addEventListener('change', () => {
          if (!server && Object.values(SERVICE_DEFAULT_PORTS).includes(Number(form.port.value))) {
            form.port.value = SERVICE_DEFAULT_PORTS[form.type.value];
          }
          updateHint();
        });
      },
      async onSubmit(form) {
        const body = {
          type: form.type.value,
          host: form.host.value,
          port: Number(form.port.value),
          enabled: form.enabled.checked,
          note: form.note.value,
        };
        if (server) await api('PUT', `/api/admin/service-servers/${server.id}`, body);
        else await api('POST', '/api/admin/service-servers', body);
        toast('Yardımcı servis kaydedildi');
      },
    }).then((r) => (r === null ? null : loadAll()));
  }

  // ---------------------------------------------------------------- Yükleme ve Olaylar

  async function loadAll() {
    [profiles, gameServers, serviceServers] = await Promise.all([
      api('GET', '/api/admin/server-profiles'),
      api('GET', '/api/admin/servers'),
      api('GET', '/api/admin/service-servers'),
    ]);
    renderGameServers();
    renderServiceServers();
  }

  $('gameServerRows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const server = gameServers.find((s) => s.id === button.closest('tr').dataset.id);
    if (!server) return;
    try {
      if (button.dataset.action === 'probe') return probeGameServer(server);
      if (button.dataset.action === 'edit') return openGameServerModal(server);
      if (button.dataset.action === 'toggle') await api('PUT', `/api/admin/servers/${server.id}`, { enabled: !server.enabled });
      if (button.dataset.action === 'delete') {
        if (!(await KO.confirm(`${server.name} sunucusu silinsin mi?`, { title: 'Sunucuyu sil', confirmText: 'Sil', danger: true }))) return;
        await api('DELETE', `/api/admin/servers/${server.id}`);
        toast('Sunucu silindi');
      }
      await loadAll();
    } catch (err) {
      toast(err.message, true);
    }
  });

  $('serviceServerRows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const server = serviceServers.find((s) => s.id === button.closest('tr').dataset.id);
    if (!server) return;
    try {
      if (button.dataset.action === 'edit') return openServiceServerModal(server);
      if (button.dataset.action === 'toggle') await api('PUT', `/api/admin/service-servers/${server.id}`, { enabled: !server.enabled });
      if (button.dataset.action === 'delete') {
        if (!(await KO.confirm(`${SERVICE_TYPES[server.type]} ${server.host}:${server.port} silinsin mi?`, { title: 'Servisi sil', confirmText: 'Sil', danger: true }))) return;
        await api('DELETE', `/api/admin/service-servers/${server.id}`);
        toast('Servis silindi');
      }
      await loadAll();
    } catch (err) {
      toast(err.message, true);
    }
  });

  $('serviceFilter').addEventListener('change', renderServiceServers);
  $('btnNewGameServer').addEventListener('click', () => openGameServerModal(null));
  $('btnNewServiceServer').addEventListener('click', () => openServiceServerModal(null));

  await KO.init('servers');
  await loadAll();
})();
