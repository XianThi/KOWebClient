'use strict';

(async () => {
  const { $, escapeHtml, api, toast, formatBytes, formatDuration, formatDate } = KO;
  let data = null;
  const pendingActions = new Set();
  // Yazılmakta olan alanlar yenilemede ezilmesin
  const drafts = new Map();

  const cpuText = (v) => (typeof v === 'number' ? `%${v.toLocaleString('tr-TR', { maximumFractionDigits: 1 })}` : '—');

  async function load() {
    data = await api('GET', '/api/admin/processes');
    render();
  }

  function render() {
    const { summary, system, currentBuild } = data;
    $('statRunning').textContent = summary.running;
    $('statPlayers').textContent = `${summary.players} karakter yüklü`;
    $('statRegistered').textContent = summary.registered;
    $('statRam').textContent = formatBytes(summary.memoryBytes);
    $('statCpu').textContent = `%${summary.cpuPercent.toLocaleString('tr-TR')}`;
    $('statSysRam').textContent = `Sunucu: ${formatBytes(system.memoryUsed)} / ${formatBytes(system.memoryTotal)}`;
    $('statSysCpu').textContent = `Sunucu: ${system.cpuPercent === null ? '—' : `%${system.cpuPercent.toLocaleString('tr-TR')}`} · ${system.cores} çekirdek`;

    $('buildError').hidden = !data.buildError;
    $('buildError').textContent = data.buildError || '';
    if (currentBuild) {
      $('currentBuild').textContent = currentBuild.label ? `${currentBuild.label} (${currentBuild.fileName})` : `${currentBuild.fileName} · etiketsiz`;
      if (document.activeElement !== $('buildLabel') && !drafts.has('buildLabel')) $('buildLabel').value = currentBuild.label || '';
    } else {
      $('currentBuild').textContent = '-';
    }

    $('processRows').innerHTML = data.processes.map(processRow).join('') ||
      '<tr><td colspan="5" class="muted pad">Kayıtlı süreç yok. Yukarıdan "Kayıt ekle" veya "Yeni Manager başlat" ile oluşturun.</td></tr>';

    // Yenileme sırasında kullanıcının düzenlediği alanları geri yükle
    for (const [key, value] of drafts) {
      const el = document.querySelector(`[data-draft="${key}"]`);
      if (el) el.value = value;
    }

    $('externalCard').hidden = data.externals.length === 0;
    $('externalRows').innerHTML = data.externals.map((m) => `
      <tr>
        <td><strong class="text-gold">${escapeHtml(m.managerName)}</strong><div class="muted small">v${escapeHtml(m.stats?.version || '?')}</div></td>
        <td>${escapeHtml(m.stats?.machine || '-')}<div class="muted small">PID ${escapeHtml(m.stats?.pid || '-')} · ${escapeHtml(m.stats?.address || '')}</div></td>
        <td><div class="proc-meta"><span>RAM</span><span>${m.stats?.memoryBytes ? formatBytes(m.stats.memoryBytes) : '—'}</span><span>CPU</span><span>${cpuText(m.stats?.cpuPercent)}</span></div></td>
        <td class="num">${m.stats?.players ?? 0}${m.stats?.maxCharacters ? ` / ${m.stats.maxCharacters}` : ''}</td>
        <td class="small">${formatDate(m.stats?.connectedAt)}</td>
      </tr>`).join('');
  }

  function processRow(p) {
    const busy = p.busy || pendingActions.has(p.id);
    const stats = p.stats;
    let status;
    if (busy) status = '<span class="badge badge-warn">İşlem sürüyor</span>';
    else if (p.running && stats) status = '<span class="badge badge-ok">Çalışıyor</span>';
    else if (p.running) status = '<span class="badge badge-warn">Bağlanıyor</span>';
    else status = '<span class="badge">Durduruldu</span>';

    const note = [];
    if (p.build && !p.build.label) note.push('Kayıtlı EXE onaylı değil (etiketsiz)');
    if (!p.isCurrentBuild) note.push('güncel sürüme geçirilebilir');
    if (stats?.gameData && !stats.gameData.loaded) note.push('Oyun verisi (Data.db) yüklenemedi');
    const exitInfo = !p.running && p.lastExitAt ? `Son kapanış ${formatDate(p.lastExitAt)}${p.lastExitCode !== null && p.lastExitCode !== undefined ? ` · kod ${p.lastExitCode}` : ''}` : (p.running ? `Başlangıç ${formatDate(p.startedAt)}` : 'Başlatılabilir kayıt');

    return `<tr data-id="${escapeHtml(p.id)}">
      <td>
        <div class="inline-form" style="margin-bottom:6px">
          <input data-draft="label-${escapeHtml(p.id)}" data-field="label" value="${escapeHtml(p.label)}" placeholder="Etiket ekle" maxlength="128" style="width:200px">
          <button class="btn btn-sm" data-action="saveLabel">Kaydet</button>
        </div>
        <div class="proc-name">${escapeHtml(p.label || p.build?.label || p.managerName)}</div>
        <div class="small muted">${escapeHtml(p.managerName)} · ${escapeHtml(p.build?.fileName || 'sürüm yok')}${p.build?.label ? ` · <span class="text-gold">${escapeHtml(p.build.label)}</span>` : ''}</div>
        <div class="proc-path">${escapeHtml(p.build?.path || '')}</div>
        <div class="proc-path">SHA ${escapeHtml((p.build?.id || '').slice(0, 16))}</div>
        <div class="inline-form small" style="margin-top:8px">Karakter sayısı
          <input data-draft="max-${escapeHtml(p.id)}" data-field="max" type="number" min="0" max="1000" value="${p.maxCharacters}" style="width:80px">
          <button class="btn btn-sm" data-action="saveMax">Kaydet</button>
        </div>
      </td>
      <td>
        ${status}
        <div class="proc-meta" style="margin-top:8px"><span>PID</span><span>${p.pid ?? '—'}</span></div>
        <div class="muted small" style="margin-top:4px">${escapeHtml(exitInfo)}</div>
      </td>
      <td>
        <div class="proc-meta">
          <span>RAM</span><span>${stats?.memoryBytes ? formatBytes(stats.memoryBytes) : '—'}</span>
          <span>CPU</span><span>${cpuText(stats?.cpuPercent)}</span>
          <span>Karakter</span><span>${stats ? `${stats.players}${p.maxCharacters ? ` / ${p.maxCharacters}` : ''}` : '—'}</span>
        </div>
      </td>
      <td>
        <div style="font-weight:600;font-variant-numeric:tabular-nums">${formatDuration(p.uptimeMs)}</div>
        <div class="muted small">Toplam ${formatDuration(p.totalRuntimeMs)}</div>
        <div class="muted small">${p.runCount} kez çalıştı</div>
      </td>
      <td>
        <div class="proc-actions">
          <button class="btn btn-sm" data-action="start" ${busy || p.running ? 'disabled' : ''}>Başlat</button>
          <button class="btn btn-sm" data-action="stop" ${busy || !p.running ? 'disabled' : ''}>Durdur</button>
          <button class="btn btn-sm" data-action="restart" ${busy || !p.running ? 'disabled' : ''}>Yeniden başlat</button>
          <button class="btn btn-sm ${p.isCurrentBuild ? '' : 'active'}" data-action="upgrade" ${busy || p.isCurrentBuild ? 'disabled' : ''}>Güncelle</button>
          <button class="btn btn-sm" data-action="buildLabel" ${busy || !p.build ? 'disabled' : ''}>EXE etiketi</button>
          <button class="btn btn-sm btn-danger" data-action="delete" ${busy ? 'disabled' : ''}>Sil</button>
        </div>
        ${note.length ? `<div class="proc-note text-warn">${escapeHtml(note.join('; '))}.</div>` : ''}
      </td>
    </tr>`;
  }

  async function runAction(id, action, label) {
    pendingActions.add(id);
    render();
    try {
      await api('POST', `/api/admin/processes/${id}/${action}`, {});
      toast(label);
    } catch (err) {
      toast(err.message, true);
    } finally {
      pendingActions.delete(id);
      await load().catch(() => {});
    }
  }

  $('processRows').addEventListener('input', (e) => {
    const key = e.target.dataset.draft;
    if (key) drafts.set(key, e.target.value);
  });

  $('processRows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const row = button.closest('tr');
    const proc = data.processes.find((p) => p.id === row.dataset.id);
    if (!proc) return;
    const name = proc.label || proc.managerName;

    try {
      switch (button.dataset.action) {
        case 'start': return runAction(proc.id, 'start', `${name} başlatıldı`);
        case 'stop': return runAction(proc.id, 'stop', `${name} durduruldu`);
        case 'restart': return runAction(proc.id, 'restart', `${name} yeniden başlatıldı`);
        case 'upgrade':
          if (!(await KO.confirm(`${name} güncel EXE sürümüne geçirilsin mi?${proc.running ? ' Çalışan süreç yeniden başlatılır.' : ''}`, { title: 'Güncelle', confirmText: 'Güncelle' }))) return;
          return runAction(proc.id, 'upgrade', `${name} güncellendi`);
        case 'saveLabel': {
          const value = row.querySelector('[data-field="label"]').value;
          await api('PUT', `/api/admin/processes/${proc.id}`, { label: value });
          drafts.delete(`label-${proc.id}`);
          toast('Etiket kaydedildi');
          break;
        }
        case 'saveMax': {
          const value = Number(row.querySelector('[data-field="max"]').value);
          await api('PUT', `/api/admin/processes/${proc.id}`, { maxCharacters: value });
          drafts.delete(`max-${proc.id}`);
          toast(proc.running ? 'Karakter sayısı kaydedildi ve çalışan Manager\'a uygulandı' : 'Karakter sayısı kaydedildi');
          break;
        }
        case 'buildLabel': {
          const label = await KO.prompt({
            title: 'EXE etiketi',
            label: `${proc.build.fileName} sürümü için etiket`,
            value: proc.build.label || '',
            placeholder: 'Örn: 2026-10-31 kararlı',
            hint: 'Etiketli sürümler onaylı kabul edilir. Boş bırakırsanız etiket kaldırılır.',
            required: false,
          });
          if (label === null) return;
          await api('PUT', `/api/admin/builds/${proc.build.id}`, { label });
          toast('EXE etiketi kaydedildi');
          break;
        }
        case 'delete':
          if (!(await KO.confirm(`${name} kaydı silinsin mi?${proc.running ? ' Süreç durdurulur.' : ''}`, { title: 'Kaydı sil', confirmText: 'Sil', danger: true }))) return;
          pendingActions.add(proc.id);
          render();
          try {
            await api('DELETE', `/api/admin/processes/${proc.id}`);
            toast('Kayıt silindi');
          } finally {
            pendingActions.delete(proc.id);
          }
          break;
        default:
          return;
      }
      await load();
    } catch (err) {
      toast(err.message, true);
    }
  });

  $('buildLabelForm').addEventListener('submit', async (e) => {
    e.preventDefault();
    try {
      await api('PUT', '/api/admin/builds/current', { label: $('buildLabel').value });
      drafts.delete('buildLabel');
      toast('EXE etiketi kaydedildi');
      await load();
    } catch (err) {
      toast(err.message, true);
    }
  });
  $('buildLabel').addEventListener('input', () => drafts.set('buildLabel', $('buildLabel').value));

  $('newProcessForm').addEventListener('submit', async (e) => {
    e.preventDefault();
    const start = e.submitter?.dataset.start === '1';
    const buttons = e.target.querySelectorAll('button');
    buttons.forEach((b) => { b.disabled = true; });
    try {
      await api('POST', '/api/admin/processes', { label: $('newLabel').value, maxCharacters: Number($('newMax').value || 0), start });
      $('newLabel').value = '';
      toast(start ? 'Yeni Manager başlatıldı' : 'Kayıt eklendi');
      await load();
    } catch (err) {
      toast(err.message, true);
    } finally {
      buttons.forEach((b) => { b.disabled = false; });
    }
  });

  $('btnRefresh').addEventListener('click', () => load().catch((err) => toast(err.message, true)));
  $('btnGameData').addEventListener('click', async () => {
    try {
      const data = await api('POST', '/api/admin/gamedata/reload', {});
      if (data.error) toast(`Data.db okunamadı: ${data.error}`, true);
      else toast(`Data.db yeniden okundu. Çalışan Manager'lar yeni veriyi yeniden başlatınca alır.`);
    } catch (err) {
      toast(err.message, true);
    }
  });

  await KO.init('managers');
  await load();
  setInterval(() => {
    // Kullanıcı bir alana yazarken tablo yeniden çizilmez (odak kaybolmasın).
    const typing = document.activeElement?.matches?.('#processRows input, #buildLabel, #newProcessForm input');
    if (!document.querySelector('.modal-backdrop') && pendingActions.size === 0 && !typing) load().catch(() => {});
  }, 2000);
})();
