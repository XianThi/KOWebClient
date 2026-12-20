'use strict';

(async () => {
  const { $, escapeHtml, api, toast, formatDate } = KO;

  const URL_KEY = 'ko-proxy-test-url';
  let proxies = [];
  let warpOverview = { installed: true, runningCount: 0 };
  let defaultTestUrl = 'https://www.google.com.tr';

  async function load() {
    [proxies, warpOverview] = await Promise.all([
      api('GET', '/api/admin/proxies'),
      api('GET', '/api/admin/warp/status').catch(() => ({ installed: false, runningCount: 0 })),
    ]);
    $('btnInstallWarp').hidden = !!warpOverview.installed;
    render();
  }

  function testCell(p) {
    const t = p.lastTest;
    if (!t) return '<span class="muted">-</span>';
    const meta = `<div class="muted small">${escapeHtml(t.target || '')}<br>${formatDate(t.at)}</div>`;
    return t.ok
      ? `<span class="badge badge-ok">HTTP ${t.status ?? '?'} · ${t.ms} ms</span>${meta}`
      : `<span class="badge badge-err" title="${escapeHtml(t.error)}">Hata</span><div class="small text-err">${escapeHtml(t.error)}</div>${meta}`;
  }

  function matches(p) {
    const query = $('proxySearch').value.trim().toLowerCase();
    if (query && ![p.name, p.host, String(p.port), p.username, p.note].some((v) => String(v || '').toLowerCase().includes(query))) return false;
    const f = $('proxyFilter').value;
    if (f === 'archived') return !!p.archived;
    if (p.archived) return false;
    switch (f) {
      case 'enabled': return p.enabled;
      case 'disabled': return !p.enabled;
      case 'ok': return p.lastTest?.ok === true;
      case 'fail': return p.lastTest?.ok === false;
      default: return true;
    }
  }

  function warpModeLabel(cfg) {
    if (!cfg) return 'MASQUE HTTP/2';
    const proto = cfg.mode === 'http3' ? 'HTTP/3' : cfg.mode === 'l4' ? 'L4' : 'HTTP/2';
    const ip = cfg.ipMode === 'ipv6' ? 'IPv6' : cfg.ipMode === 'ipv4' ? 'IPv4' : 'Dual';
    return `${proto} · ${ip}`;
  }

  function statusCell(p) {
    if (p.archived) {
      const reason = p.archivedReason ? `<div class="small text-err">${escapeHtml(p.archivedReason)}</div>` : '';
      return `<span class="badge badge-err">Arşiv</span>${reason}`;
    }
    const base = p.enabled ? '<span class="badge badge-ok">Aktif</span>' : '<span class="badge">Pasif</span>';
    if (p.type !== 'warp') return base;
    const ws = p.warpStatus || { state: 'stopped' };
    let tunnel = '<span class="badge">Tünel durdu</span>';
    if (ws.state === 'running') tunnel = '<span class="badge badge-ok">Tünel açık</span>';
    else if (ws.state === 'starting') tunnel = '<span class="badge badge-warn">Başlatılıyor...</span>';
    else if (ws.state === 'error') tunnel = `<span class="badge badge-err" title="${escapeHtml(ws.error || '')}">Tünel hatası</span>`;
    const errLine = ws.state === 'error' && ws.error ? `<div class="small text-err">${escapeHtml(ws.error)}</div>` : '';
    return `${base} ${tunnel}${errLine}`;
  }

  function addressCell(p) {
    if (p.type !== 'warp') return `${escapeHtml(p.host)}:${p.port}`;
    const ws = p.warpStatus;
    const port = ws?.port || p.port;
    const local = port ? `127.0.0.1:${port}` : 'otomatik';
    const exit = ws?.exitIp
      ? `<div class="muted small">Çıkış: ${escapeHtml(ws.exitIp)}${ws.exitLoc ? ` (${escapeHtml(ws.exitLoc)}${ws.exitColo ? `/${escapeHtml(ws.exitColo)}` : ''})` : ''}</div>`
      : '';
    return `${escapeHtml(local)}${exit}`;
  }

  function render() {
    const archivedCount = proxies.filter((p) => p.archived).length;
    const activeTotal = proxies.length - archivedCount;
    const enabled = proxies.filter((p) => p.enabled && !p.archived).length;
    const inUse = proxies.reduce((sum, p) => sum + p.uses, 0);
    const warpCount = proxies.filter((p) => p.type === 'warp' && !p.archived).length;
    const warpSummary = warpCount ? ` · ${warpOverview.runningCount || 0}/${warpCount} WARP açık` : '';
    $('proxySummary').textContent = `(${activeTotal} kayıt · ${enabled} aktif · ${archivedCount} arşiv · ${inUse} kullanımda${warpSummary})`;

    const rows = proxies.filter(matches);
    $('proxyRows').innerHTML = rows.map((p) => {
      const full = p.maxUses > 0 && p.uses >= p.maxUses;
      const isWarp = p.type === 'warp';
      const warpRunning = isWarp && p.warpStatus?.running;
      const typeHtml = isWarp
        ? `<strong>WARP</strong><div class="muted small">${escapeHtml(warpModeLabel(p.warpConfig))}</div>`
        : escapeHtml(p.type.toUpperCase());
      const userHtml = isWarp
        ? '<span class="muted">Yerel HTTP</span>'
        : (p.username ? escapeHtml(p.username) + (p.hasPassword ? ' <span class="muted">••••</span>' : '') : '<span class="muted">-</span>');
      const warpActions = isWarp
        ? `<button class="btn btn-sm" data-action="${warpRunning ? 'warp-stop' : 'warp-start'}">${warpRunning ? 'Durdur' : 'Başlat'}</button>
           <button class="btn btn-sm" data-action="warp-rotate" title="Tüneli yeniden bağlayıp IP yenile">IP Yenile</button>`
        : '';
      return `<tr data-id="${escapeHtml(p.id)}">
        <td><strong class="text-gold">${escapeHtml(p.name)}</strong>${p.note ? `<div class="muted small">${escapeHtml(p.note)}</div>` : ''}</td>
        <td>${typeHtml}</td>
        <td class="ep">${addressCell(p)}</td>
        <td>${userHtml}</td>
        <td class="num ${full ? 'text-warn' : ''}">${p.uses} / ${p.maxUses || '∞'}</td>
        <td class="num">${p.characters}</td>
        <td>${statusCell(p)}</td>
        <td>${testCell(p)}</td>
        <td class="actions">
          ${warpActions}
          <button class="btn btn-sm" data-action="test">Test</button>
          <button class="btn btn-sm" data-action="edit">Düzenle</button>
          ${p.archived
            ? '<button class="btn btn-sm btn-primary" data-action="unarchive">Arşivden Çıkar</button>'
            : `<button class="btn btn-sm" data-action="toggle">${p.enabled ? 'Pasifleştir' : 'Aktifleştir'}</button>
               <button class="btn btn-sm" data-action="archive">Arşivle</button>`}
          <button class="btn btn-sm btn-danger" data-action="delete">Sil</button>
        </td>
      </tr>`;
    }).join('') || `<tr><td colspan="9" class="muted pad">${proxies.length ? 'Filtreye uyan proxy yok.' : 'Henüz proxy eklenmedi.'}</td></tr>`;
  }

  // Test öncesi hedef URL sorulur (varsayılan google.com.tr; son girilen hatırlanır).
  async function askTestUrl(title) {
    let last = defaultTestUrl;
    try { last = localStorage.getItem(URL_KEY) || defaultTestUrl; } catch { /* yoksay */ }
    const url = await KO.prompt({
      title,
      label: 'Test yapılacak URL',
      value: last,
      placeholder: defaultTestUrl,
      hint: 'Proxy üzerinden bu adrese HTTP/HTTPS isteği gönderilir ve yanıt kodu ile süre ölçülür. Şema yazılmazsa https:// kullanılır.',
      submitText: 'Testi başlat',
    });
    if (url === null) return null;
    const value = url || defaultTestUrl;
    try { localStorage.setItem(URL_KEY, value); } catch { /* yoksay */ }
    return value;
  }

  function openProxyModal(proxy, initialType = null) {
    return KO.modal({
      title: proxy ? `Proxy düzenle · ${proxy.name}` : (initialType === 'warp' ? 'Yeni Cloudflare WARP tüneli' : 'Yeni proxy'),
      template: 'proxyFormTpl',
      onOpen(form) {
        const type = proxy?.type || initialType || 'socks5';
        const wc = proxy?.warpConfig || {};
        form.name.value = proxy?.name || '';
        form.type.value = type;
        form.host.value = proxy && proxy.type !== 'warp' ? proxy.host : '';
        form.port.value = proxy && proxy.type !== 'warp' ? proxy.port : '';
        form.username.value = proxy?.username || '';
        form.password.placeholder = proxy?.hasPassword ? 'Değiştirmek için yazın' : '';
        form.warpMode.value = wc.mode || 'http2';
        form.warpIpMode.value = wc.ipMode || (proxy ? 'dual' : 'ipv6');
        form.warpPort.value = proxy?.type === 'warp' && proxy.port ? proxy.port : '';
        form.warpConnectPort.value = wc.connectPort && wc.connectPort !== 443 ? wc.connectPort : '';
        form.maxUses.value = proxy?.maxUses || '';
        form.enabled.checked = proxy ? proxy.enabled : true;
        form.note.value = proxy?.note || '';

        const syncVisibility = () => {
          const isWarp = form.type.value === 'warp';
          for (const el of form.querySelectorAll('[data-standard-fields]')) el.hidden = isWarp;
          for (const el of form.querySelectorAll('[data-warp-fields]')) el.hidden = !isWarp;
          form.querySelector('[data-clear-password]').hidden = isWarp || !proxy?.hasPassword;
          form.host.required = !isWarp;
          form.port.required = !isWarp;
        };
        form.type.addEventListener('change', syncVisibility);
        syncVisibility();
      },
      async onSubmit(form) {
        const isWarp = form.type.value === 'warp';
        const body = isWarp
          ? {
            name: form.name.value,
            type: 'warp',
            host: '127.0.0.1',
            port: Number(form.warpPort.value || 0),
            warpConfig: {
              mode: form.warpMode.value,
              ipMode: form.warpIpMode.value,
              connectPort: Number(form.warpConnectPort.value || 443),
            },
            maxUses: Number(form.maxUses.value || 0),
            enabled: form.enabled.checked,
            note: form.note.value,
          }
          : {
            name: form.name.value,
            type: form.type.value,
            host: form.host.value,
            port: Number(form.port.value),
            username: form.username.value,
            password: form.password.value,
            maxUses: Number(form.maxUses.value || 0),
            enabled: form.enabled.checked,
            note: form.note.value,
          };
        if (proxy) {
          body.clearPassword = !isWarp && form.clearPassword.checked;
          await api('PUT', `/api/admin/proxies/${proxy.id}`, body);
        } else {
          await api('POST', '/api/admin/proxies', body);
        }
        toast(isWarp ? 'WARP proxy kaydedildi' : 'Proxy kaydedildi');
      },
    }).then((r) => (r === null ? null : load()));
  }

  $('proxyRows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const proxy = proxies.find((p) => p.id === button.closest('tr').dataset.id);
    if (!proxy) return;

    try {
      switch (button.dataset.action) {
        case 'warp-start': {
          button.disabled = true;
          button.textContent = 'Başlatılıyor...';
          await api('POST', `/api/admin/proxies/${proxy.id}/warp/start`, {});
          toast(`${proxy.name}: WARP tüneli başlatıldı`);
          break;
        }
        case 'warp-stop': {
          button.disabled = true;
          await api('POST', `/api/admin/proxies/${proxy.id}/warp/stop`, {});
          toast(`${proxy.name}: WARP tüneli durduruldu`);
          break;
        }
        case 'warp-rotate': {
          button.disabled = true;
          button.textContent = 'Yenileniyor...';
          const updated = await api('POST', `/api/admin/proxies/${proxy.id}/warp/rotate`, { resetIdentity: true });
          const ip = updated.warpStatus?.exitIp;
          toast(ip ? `${proxy.name}: Yeni çıkış IP ${ip}` : `${proxy.name}: WARP tüneli yenilendi`);
          break;
        }
        case 'edit':
          return openProxyModal(proxy);
        case 'test': {
          const url = await askTestUrl(`Proxy testi · ${proxy.name}`);
          if (url === null) return;
          button.disabled = true;
          button.textContent = 'Test ediliyor...';
          const updated = await api('POST', `/api/admin/proxies/${proxy.id}/test`, { url });
          const t = updated.lastTest;
          toast(t.ok ? `${proxy.name}: HTTP ${t.status} · ${t.ms} ms` : `${proxy.name}: ${t.error}`, !t.ok);
          break;
        }
        case 'toggle':
          await api('PUT', `/api/admin/proxies/${proxy.id}`, { enabled: !proxy.enabled });
          break;
        case 'archive':
          await api('POST', `/api/admin/proxies/${proxy.id}/archive`, { reason: 'Manuel arşivlendi' });
          toast('Proxy arşivlendi');
          break;
        case 'unarchive':
          await api('POST', `/api/admin/proxies/${proxy.id}/unarchive`, {});
          toast('Proxy arşivden çıkarıldı');
          break;
        case 'delete':
          if (!(await KO.confirm(`${proxy.name} silinsin mi?${proxy.characters ? ` ${proxy.characters} karakterin varsayılan proxy'si kaldırılır.` : ''}`, { title: 'Proxy sil', confirmText: 'Sil', danger: true }))) return;
          await api('DELETE', `/api/admin/proxies/${proxy.id}`);
          toast('Proxy silindi');
          break;
        default:
          return;
      }
      await load();
    } catch (err) {
      toast(err.message, true);
      await load();
    }
  });

  $('btnNewProxy').addEventListener('click', () => openProxyModal(null));
  $('btnNewWarp').addEventListener('click', () => openProxyModal(null, 'warp'));
  $('btnInstallWarp').addEventListener('click', async (e) => {
    const button = e.currentTarget;
    button.disabled = true;
    button.textContent = 'İndiriliyor...';
    try {
      await api('POST', '/api/admin/warp/install', {});
      toast('Cloudflare WARP (usque) kuruldu');
      await load();
    } catch (err) {
      toast(err.message, true);
    } finally {
      button.disabled = false;
      button.textContent = 'WARP Kur';
    }
  });

  $('btnImport').addEventListener('click', async () => {
    const result = await KO.modal({
      title: 'Toplu proxy ekle',
      template: 'importFormTpl',
      wide: true,
      submitText: 'Ekle',
      onSubmit: (form) => api('POST', '/api/admin/proxies/import', {
        text: form.text.value,
        type: form.type.value,
        maxUses: Number(form.maxUses.value || 0),
      }),
    });
    if (!result || result === true) return;
    await load();
    if (result.errors.length) toast(`${result.added} proxy eklendi, ${result.errors.length} satır atlandı: ${result.errors.slice(0, 3).join(' | ')}`, true);
    else toast(`${result.added} proxy eklendi`);
  });

  $('btnTestAll').addEventListener('click', async (e) => {
    const button = e.currentTarget;
    const url = await askTestUrl('Tüm proxyleri test et');
    if (url === null) return;
    button.disabled = true;
    button.textContent = 'Test ediliyor...';
    try {
      proxies = await api('POST', '/api/admin/proxies/test-all', { url, autoArchiveFailed: true });
      render();
      const ok = proxies.filter((p) => !p.archived && p.lastTest?.ok).length;
      const arch = proxies.filter((p) => p.archived).length;
      toast(`${ok} proxy başarılı · ${arch} başarısız proxy arşivde`);
    } catch (err) {
      toast(err.message, true);
    } finally {
      button.disabled = false;
      button.textContent = 'Tümünü test et';
    }
  });

  $('proxySearch').addEventListener('input', render);
  $('proxyFilter').addEventListener('change', render);

  await KO.init('proxies');
  defaultTestUrl = (await api('GET', '/api/admin/proxies/test-url')).url || defaultTestUrl;
  await load();
  // Kullanım sayıları karakterler bağlandıkça değişir.
  setInterval(() => { if (!document.querySelector('.modal-backdrop')) load().catch(() => {}); }, 10000);
})();
