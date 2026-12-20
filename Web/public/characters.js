'use strict';

(async () => {
  const { $, escapeHtml, api, toast } = KO;
  const state = { characters: [], servers: [], proxies: [], gameAccounts: [] };

  async function load() {
    [state.characters, state.servers, state.proxies, state.gameAccounts] = await Promise.all([
      api('GET', '/api/admin/characters'),
      api('GET', '/api/admin/servers'),
      api('GET', '/api/admin/proxies'),
      api('GET', '/api/admin/game-accounts'),
    ]);
    fillFilters();
    render();
  }

  function options(list, label, value, empty) {
    return (empty !== undefined ? `<option value="">${escapeHtml(empty)}</option>` : '') +
      list.map((x) => `<option value="${escapeHtml(x.id)}" ${x.id === value ? 'selected' : ''}>${escapeHtml(label(x))}</option>`).join('');
  }

  function fillFilters() {
    const server = $('fServer').value || new URLSearchParams(location.search).get('server') || '';
    $('fServer').innerHTML = options(state.servers, (s) => s.name, server, 'Tümü');
  }

  function render() {
    const query = $('fSearch').value.trim().toLowerCase();
    const server = $('fServer').value;
    const loaded = $('fLoaded').value;

    const archivedTotal = state.characters.filter((c) => c.archived).length;
    const rows = state.characters
      .filter((c) => (loaded === 'archived' ? !!c.archived : !c.archived))
      .filter((c) => !server || c.serverId === server)
      .filter((c) => !loaded || loaded === 'archived' || (loaded === 'loaded' ? !!c.manager : !c.manager))
      .filter((c) => !query || [c.name, c.gameAccountName, c.serverName, c.note, c.archivedReason, c.manager].some((v) => String(v || '').toLowerCase().includes(query)))
      .sort((a, b) => (a.name || a.gameAccountName || '').localeCompare(b.name || b.gameAccountName || ''));

    $('summary').textContent = `${rows.length} / ${state.characters.length - archivedTotal} aktif karakter · ${state.characters.filter((c) => c.manager).length} yüklü · ${archivedTotal} arşiv/banlı`;
    $('rows').innerHTML = rows.map((c) => `
      <tr data-id="${escapeHtml(c.id)}">
        <td>${c.name ? `<strong class="text-gold">${escapeHtml(c.name)}</strong>` : '<span class="muted">Karakter yok</span>'}${c.archived && c.archivedReason ? `<div class="small" style="color:#f87171">${escapeHtml(c.archivedReason)}</div>` : ''}${c.note ? `<div class="muted small">${escapeHtml(c.note)}</div>` : ''}</td>
        <td>${escapeHtml(c.gameAccountName || '-')}</td>
        <td>${c.serverId ? `${escapeHtml(c.serverName || '-')}${c.serverEnabled ? '' : ' <span class="badge">Pasif</span>'}` : '<span class="muted">-</span>'}</td>
        <td>${escapeHtml(c.proxyName || '-')}</td>
        <td>${c.archived ? '<span class="badge" style="background:rgba(239,68,68,.2);color:#f87171">Arşiv / Banlı</span>' : (c.manager ? `<span class="badge badge-ok">${escapeHtml(c.manager)}</span>` : '<span class="muted">-</span>')}</td>
        <td>${c.stage ? `<span class="stage stage-${escapeHtml(c.stage)}">${escapeHtml(c.stage)}</span>` : '<span class="muted">-</span>'}</td>
        <td class="actions">
          ${!c.archived && c.gameAccountId ? `<a class="btn btn-sm btn-primary" href="/test.html?gameAccountId=${encodeURIComponent(c.gameAccountId)}${c.serverId ? `&serverId=${encodeURIComponent(c.serverId)}` : ''}">Giriş testi</a>` : ''}
          <button class="btn btn-sm" data-action="edit">Düzenle</button>
          ${c.archived
            ? '<button class="btn btn-sm btn-primary" data-action="unarchive">Arşivden Çıkar</button>'
            : `<button class="btn btn-sm" data-action="unload" ${c.manager ? '' : 'disabled'}>Manager'dan kaldır</button>
               <button class="btn btn-sm" data-action="archive">Arşivle</button>`}
          <button class="btn btn-sm btn-danger" data-action="delete">Sil</button>
        </td>
      </tr>`).join('') || `<tr><td colspan="7" class="muted">${state.characters.length ? 'Filtreye uyan karakter yok.' : 'Henüz eşleştirme yok.'}</td></tr>`;
  }

  function openModal(character) {
    return KO.modal({
      title: character ? `Eşleştirmeyi düzenle · ${character.name}` : 'Yeni eşleştirme',
      template: 'characterFormTpl',
      onOpen(form) {
        form.serverId.innerHTML = options(
          state.servers,
          (s) => `${s.name} [${s.config?.protocol === 'ko_1298' ? 'KO 1298' : 'USKO'}]${s.enabled ? '' : ' (pasif)'}`,
          character ? character.serverId : $('fServer').value,
          'Sunucu yok',
        );
        // Başka bir eşleştirmede kullanılan oyun hesapları seçilemez
        const used = new Set(state.characters.filter((c) => c.gameAccountId && c.id !== character?.id).map((c) => c.gameAccountId));
        form.gameAccountId.innerHTML = '<option value="">Oyun hesabı yok</option>' + state.gameAccounts.filter((g) => !g.archived || g.id === character?.gameAccountId).map((g) => `<option value="${escapeHtml(g.id)}"
          ${g.id === character?.gameAccountId ? 'selected' : ''} ${used.has(g.id) ? 'disabled' : ''}>${escapeHtml(g.account)}${g.label ? ` · ${escapeHtml(g.label)}` : ''}${used.has(g.id) ? ' (eşleştirilmiş)' : ''}</option>`).join('');
        form.proxyId.innerHTML = options(state.proxies.filter((p) => (!p.archived && p.enabled) || p.id === character?.proxyId), (p) => `${p.name} · ${p.type}`, character?.proxyId, 'Proxy yok');
        form.name.value = character?.name || '';
        form.note.value = character?.note || '';
        form.querySelector('[data-bulk]').hidden = !!character;
      },
      async onSubmit(form) {
        const body = {
          gameAccountId: form.gameAccountId.value || null,
          serverId: form.serverId.value || null,
          name: form.name.value,
          proxyId: form.proxyId.value || null,
          note: form.note.value,
        };
        if (character) {
          await api('PUT', `/api/admin/characters/${character.id}`, body);
          toast('Eşleştirme güncellendi');
          return true;
        }
        const extra = form.bulk.value.split(/\r?\n/).map((s) => s.trim()).filter(Boolean);
        const names = [...new Set([body.name.trim(), ...extra])].filter((n, i, all) => n || all.length === 1);
        if (names.length > 1 && body.gameAccountId) throw new Error('Bir oyun hesabı tek eşleştirmede kullanılır; ek karakterler için hesabı boş bırakın');
        const errors = [];
        for (const name of names) {
          try {
            await api('POST', '/api/admin/characters', { ...body, name });
          } catch (err) {
            errors.push(`${name}: ${err.message}`);
          }
        }
        if (errors.length === names.length) throw new Error(errors.join(' · '));
        if (errors.length) toast(`${names.length - errors.length} eklendi, ${errors.length} hata: ${errors.join(' · ')}`, true);
        else toast(`${names.length} karakter eşleştirildi`);
        return true;
      },
    }).then((r) => (r === null ? null : load()));
  }

  $('rows').addEventListener('click', async (e) => {
    const button = e.target.closest('button[data-action]');
    if (!button) return;
    const character = state.characters.find((c) => c.id === button.closest('tr').dataset.id);
    if (!character) return;
    try {
      switch (button.dataset.action) {
        case 'edit':
          return openModal(character);
        case 'archive':
          await api('POST', `/api/admin/characters/${character.id}/archive`, { reason: 'Manuel arşivlendi' });
          toast("Karakter arşivlendi ve Manager'dan temizlendi");
          break;
        case 'unarchive':
          await api('POST', `/api/admin/characters/${character.id}/unarchive`, {});
          toast('Karakter arşivden çıkarıldı');
          break;
        case 'unload':
          if (!(await KO.confirm(`${character.name}, ${character.manager} Manager'ından kaldırılsın mı?`, { title: 'Manager\'dan kaldır', confirmText: 'Kaldır' }))) return;
          await api('POST', `/api/admin/characters/${character.id}/unload`, {});
          toast('Karakter kaldırıldı');
          break;
        case 'delete':
          if (!(await KO.confirm(`${character.name} eşleştirmesi silinsin mi?${character.manager ? ' Karakter Manager\'dan da kaldırılır.' : ''}`, { title: 'Eşleştirmeyi sil', confirmText: 'Sil', danger: true }))) return;
          await api('DELETE', `/api/admin/characters/${character.id}`);
          toast('Eşleştirme silindi');
          break;
        default:
          return;
      }
      await load();
    } catch (err) {
      toast(err.message, true);
    }
  });

  for (const id of ['fSearch', 'fServer', 'fLoaded']) $(id).addEventListener('input', render);
  $('btnClear').addEventListener('click', () => {
    $('fSearch').value = '';
    $('fServer').value = '';
    $('fLoaded').value = '';
    history.replaceState(null, '', location.pathname);
    render();
  });
  $('btnNew').addEventListener('click', () => openModal(null));

  await KO.init('characters');
  await load();
  setInterval(() => { if (!document.querySelector('.modal-backdrop')) load().catch(() => {}); }, 5000);
})();
