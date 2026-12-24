'use strict';

(async () => {
  const { $, api, escapeHtml, formatNumber, toast, modal, confirm } = KO;

  const STORAGE_KEY = 'ko-groups-selected';
  const state = {
    groups: [],
    players: [],
    templates: [],
    activeRuns: new Map(), // charKey -> run
    selectedId: localStorage.getItem(STORAGE_KEY) || '',
    checkedKeys: new Set(),
    busy: false,
    refreshTimer: null,
  };

  await KO.init('groups');

  const navExtra = $('navExtra');
  const connBadge = document.createElement('span');
  connBadge.className = 'conn conn-off';
  connBadge.textContent = 'Bağlanıyor…';
  navExtra.appendChild(connBadge);

  function selectedGroup() {
    return state.groups.find((g) => g.id === state.selectedId) || null;
  }

  function setBusy(flag) {
    state.busy = flag;
    document.querySelectorAll('[data-busy]').forEach((b) => { b.disabled = flag; });
  }

  // ------------------------------------------------------------------ Veri yükleme

  async function refresh(silent = false) {
    try {
      const [data, tplData] = await Promise.all([
        api('GET', '/api/groups'),
        api('GET', '/api/templates').catch(() => ({ templates: [], runs: [] })),
      ]);
      state.groups = data.groups || [];
      state.players = data.players || [];
      state.templates = tplData.templates || [];
      state.activeRuns.clear();
      for (const r of tplData.runs || []) {
        if (r.status === 'running' || r.status === 'queued' || r.status === 'awaiting_recovery') {
          const k = `${r.manager}\n${r.player}`;
          if (!state.activeRuns.has(k) || r.status === 'running') state.activeRuns.set(k, r);
        }
      }
      if (!selectedGroup() && state.groups.length) {
        state.selectedId = state.groups[0].id;
        localStorage.setItem(STORAGE_KEY, state.selectedId);
      }
      // Seçili gruptan çıkmış üyelerin checkbox'larını temizle
      const g = selectedGroup();
      const validKeys = new Set((g?.members || []).map((m) => m.key));
      for (const k of [...state.checkedKeys]) {
        if (!validKeys.has(k)) state.checkedKeys.delete(k);
      }
      render();
    } catch (err) {
      if (!silent) toast(err.message, 'error');
    }
  }

  function scheduleRefresh() {
    if (state.refreshTimer) return;
    state.refreshTimer = setTimeout(() => {
      state.refreshTimer = null;
      refresh(true);
    }, 900);
  }

  KO.socket({
    onState(online) {
      connBadge.className = `conn ${online ? 'conn-on' : 'conn-off'}`;
      connBadge.textContent = online ? 'Canlı' : 'Bağlantı koptu';
      if (online) refresh(true);
    },
    onMessage(msg) {
      if (msg.type === 'template.run' && msg.run) {
        const k = `${msg.run.manager}\n${msg.run.player}`;
        if (msg.run.status === 'running' || msg.run.status === 'queued' || msg.run.status === 'awaiting_recovery') {
          state.activeRuns.set(k, msg.run);
        } else {
          const cur = state.activeRuns.get(k);
          if (cur && cur.id === msg.run.id) state.activeRuns.delete(k);
        }
        render();
        return;
      }
      if (msg.type === 'status' || msg.type === 'snapshot' || msg.type === 'manager') {
        scheduleRefresh();
      }
    },
  });

  // ------------------------------------------------------------------ Render

  function renderSidebar() {
    const ul = $('groupList');
    const empty = $('groupListEmpty');
    empty.hidden = state.groups.length > 0;
    ul.innerHTML = state.groups.map((g) => {
      const active = g.id === state.selectedId ? 'active' : '';
      const s = g.stats || {};
      return `<li class="${active}" data-gid="${escapeHtml(g.id)}">
        <div class="g-top">
          <span class="g-name">${escapeHtml(g.name)}</span>
          <span class="badge ${s.inGame > 0 ? 'badge-ok' : ''}">${s.inGame || 0}/${s.total || 0}</span>
        </div>
        <div class="g-meta">
          <span>Partide: ${s.inParty || 0}</span>
          <span>Bot: ${s.botsRunning || 0}</span>
          ${s.multiManager ? `<span class="badge badge-info" title="Üyeler birden fazla Manager'a dağılmış">${s.managers.length} Manager</span>` : ''}
        </div>
      </li>`;
    }).join('');
  }

  function renderSelectionInfo(g) {
    const count = state.checkedKeys.size;
    const total = g.members.length;
    $('selectionInfo').textContent = count > 0
      ? `Seçili: ${count} / ${total} karakter`
      : `Tüm grup (${total} karakter)`;
    const chkAll = $('chkAll');
    chkAll.checked = total > 0 && count === total;
    chkAll.indeterminate = count > 0 && count < total;
  }

  function renderMemberRow(m) {
    const checked = state.checkedKeys.has(m.key) ? 'checked' : '';
    const href = `/character.html?manager=${encodeURIComponent(m.manager)}&player=${encodeURIComponent(m.player)}`;
    const stageCls = m.stage === 'InGame'
      ? (m.dead ? 'badge-err' : 'badge-ok')
      : (m.stage === 'Offline' ? '' : 'badge-warn');
    const stageText = m.dead ? 'Ölü' : m.stage;
    const px = Array.isArray(m.position) ? m.position[0] : m.position?.x;
    const pz = Array.isArray(m.position) ? m.position[2] : m.position?.z;
    const posText = Number.isFinite(Number(px)) && Number.isFinite(Number(pz))
      ? `${Math.round(Number(px))}, ${Math.round(Number(pz))}`
      : '—';
    const zoneText = m.zoneName || (m.zone != null ? `Zone ${m.zone}` : '—');
    const partyBadge = m.inParty
      ? (m.isPartyLeader
        ? `<span class="badge badge-gold">Parti Lideri (${m.partyCount}/8)</span>`
        : `<span class="badge badge-ok">Partide (${m.partyCount}/8)</span>`)
      : '<span class="muted small">Partisiz</span>';
    const botBadge = m.botRunning
      ? '<span class="badge badge-ok">Bot Çalışıyor</span>'
      : (m.active ? '<span class="badge badge-warn">Aktif (Durgun)</span>' : '<span class="muted small">Kapalı</span>');
    const targetText = m.target?.name ? `<div class="muted small">Hedef: ${escapeHtml(m.target.name)}</div>` : '';
    const run = state.activeRuns.get(m.key);
    const runBadge = run
      ? `<div style="margin-top:3px"><span class="badge ${run.status === 'running' ? 'badge-info' : 'badge-warn'}">${escapeHtml(run.templateName)}: ${escapeHtml(run.status)} (Adım ${Number(run.stepIndex || 0) + 1})</span></div>`
      : '';
    const profileTag = m.isKo1298 ? ' <span class="badge badge-info">1298</span>' : '';

    return `<tr>
      <td><input type="checkbox" data-member-chk="${escapeHtml(m.key)}" ${checked}></td>
      <td>
        ${m.isGroupLeader ? '<span class="leader-star" title="Grup Lideri">★</span>' : ''}
        <a href="${href}" style="font-weight:600">${escapeHtml(m.characterName)}</a>${profileTag}
        <div class="muted small">${escapeHtml(m.player)}${m.role ? ` · ${escapeHtml(m.role)}` : ''}${m.serverName ? ` · ${escapeHtml(m.serverName)}` : ''}</div>
      </td>
      <td>
        <span class="badge ${m.managerOnline ? 'badge-ok' : 'badge-err'}">${escapeHtml(m.manager)}</span>
      </td>
      <td><span class="badge ${stageCls}">${escapeHtml(stageText)}</span>${m.sitting ? ' <span class="muted small">Oturuyor</span>' : ''}</td>
      <td>${m.level ? `<strong>Lv ${m.level}</strong>` : '<span class="muted">—</span>'}<div class="muted small">${escapeHtml(m.className || '')}</div></td>
      <td><div>${escapeHtml(zoneText)}</div><div class="muted small">${escapeHtml(posText)}</div></td>
      <td class="hp-mp">
        ${m.maxHp ? `<div class="hp">HP ${formatNumber(m.hp)} / ${formatNumber(m.maxHp)}</div>
                     <div class="mp">MP ${formatNumber(m.mp)} / ${formatNumber(m.maxMp)}</div>` : '<span class="muted">—</span>'}
        ${m.stage === 'InGame' ? `<div class="muted small" style="color:var(--gold-bright)">${formatNumber(m.gold || 0)} Noah</div>` : ''}
      </td>
      <td>${partyBadge}</td>
      <td>${botBadge}${targetText}${runBadge}</td>
    </tr>`;
  }

  function renderTradeControls(g) {
    const fromSel = $('tradeFrom'), toSel = $('tradeTo'), modeSel = $('tradeMode');
    if (!fromSel || !toSel) return;
    const online = (g.members || []).filter((m) => m.stage === 'InGame');
    const prevFrom = fromSel.value, prevTo = toSel.value;
    if (!online.length) {
      fromSel.innerHTML = '<option value="">Oyunda üye yok</option>';
      toSel.innerHTML = '<option value="">Oyunda üye yok</option>';
      return;
    }
    const byRich = [...online].sort((a, b) => (b.gold || 0) - (a.gold || 0));
    const byPoor = [...online].sort((a, b) => (a.gold || 0) - (b.gold || 0));
    const opts = (list) => list.map((m) => `<option value="${escapeHtml(m.key)}">${escapeHtml(m.characterName)} · ${formatNumber(m.gold || 0)} Noah</option>`).join('');
    fromSel.innerHTML = opts(byRich);
    toSel.innerHTML = opts(byPoor);
    if (prevFrom && [...fromSel.options].some((o) => o.value === prevFrom)) fromSel.value = prevFrom;
    if (prevTo && [...toSel.options].some((o) => o.value === prevTo)) toSel.value = prevTo;
    else if (toSel.value === fromSel.value && byPoor.length > 1) toSel.value = byPoor.find((m) => m.key !== fromSel.value)?.key || toSel.value;
    if (modeSel && modeSel.dataset.gid !== g.id) {
      modeSel.value = g.policy?.autoNoah?.mode === 'inplace' ? 'inplace' : 'town';
      modeSel.dataset.gid = g.id;
    }
  }

  function render() {
    renderSidebar();
    const g = selectedGroup();
    $('emptyState').hidden = !!g;
    $('groupView').hidden = !g;
    if (!g) return;

    const p = g.policy || {};
    const s = g.stats || {};
    $('gTitle').textContent = g.name;
    $('gNote').textContent = g.note || `${s.total || 0} üye · ${s.inGame || 0} oyunda · ${s.inParty || 0} partide`;

    const pills = [];
    if (s.multiManager) pills.push(`<span class="badge badge-info">Çoklu Manager (${s.managers.join(', ')})</span>`);
    pills.push(`<span class="badge ${p.follow ? 'badge-ok' : ''}">Takip: ${p.follow ? `Açık (${p.followDistance}m)` : 'Kapalı'}</span>`);
    pills.push(`<span class="badge ${p.assist ? 'badge-ok' : ''}">Lider Hedefi (Assist): ${p.assist ? 'Açık' : 'Kapalı'}</span>`);
    if (p.assist) {
      pills.push(`<span class="badge ${p.crossManagerAssist ? 'badge-gold' : ''}">Çapraz-Manager Assist: ${p.crossManagerAssist ? 'Açık' : 'Kapalı'}</span>`);
    }
    pills.push(`<span class="badge">Kademeli Gecikme: ${p.staggerMs ?? 500} ms</span>`);
    pills.push(`<span class="badge">Restart Kurtarma: ${p.recoveryTimeoutSec ?? 60}s${p.autoRejoinOnRestart ? ' · Oto-Parti' : ''}</span>`);
    if (p.autoNoah?.enabled) {
      pills.push(`<span class="badge badge-gold">Oto Noah: ${p.autoNoah.mode === 'inplace' ? 'Yerinde' : 'Kasaba'} (&lt;${formatNumber(p.autoNoah.minGold)} → ${formatNumber(p.autoNoah.targetGold)})</span>`);
    }
    $('gPolicyStrip').innerHTML = pills.join('');

    const staggerInput = $('batchStagger');
    if (document.activeElement !== staggerInput && staggerInput.dataset.gid !== g.id) {
      staggerInput.value = p.staggerMs ?? 500;
      staggerInput.dataset.gid = g.id;
    }

    $('membersHeading').textContent = `Grup Üyeleri (${g.members.length})`;
    const tplSel = $('groupTplSelect');
    if (tplSel) {
      const prev = tplSel.value;
      tplSel.innerHTML = state.templates.length
        ? state.templates.map((t) => `<option value="${escapeHtml(t.id)}">${escapeHtml(t.name)} (${(t.steps || []).length} adım)</option>`).join('')
        : '<option value="">Henüz kayıtlı şablon yok</option>';
      if (prev && [...tplSel.options].some((o) => o.value === prev)) tplSel.value = prev;
    }
    $('memberRows').innerHTML = g.members.length
      ? g.members.map(renderMemberRow).join('')
      : '<tr><td colspan="9" class="muted" style="text-align:center;padding:24px">Bu grupta henüz üye yok. "Grubu Düzenle" ile karakter ekleyin.</td></tr>';
    renderSelectionInfo(g);
    renderTradeControls(g);
  }

  function showResults(title, data) {
    const card = $('resultCard');
    card.hidden = false;
    $('resultTitle').textContent = `${title} — ${data.okCount ?? 0}/${data.total ?? 0} başarılı`;
    const rows = data.results || [];
    $('resultLog').innerHTML = rows.map((r) => {
      const cls = r.ok ? 'ok' : 'fail';
      const detail = r.ok
        ? (r.skipped ? 'Atlandı (zaten bu durumda)' : (r.invited !== undefined ? `Tamam (${r.invited} davet gönderildi)` : 'Tamam'))
        : (r.error || 'Hata');
      return `<div class="result-item ${cls}">
        <div>
          <strong>${escapeHtml(r.characterName || r.player)}</strong>
          <span class="muted small">(${escapeHtml(r.manager)} · ${escapeHtml(r.player)})</span>
          ${r.role === 'leader' ? '<span class="badge badge-gold" style="margin-left:6px">Lider</span>' : ''}
        </div>
        <span class="badge ${r.ok ? 'badge-ok' : 'badge-err'}">${escapeHtml(detail)}</span>
      </div>`;
    }).join('');
  }

  // ------------------------------------------------------------------ Grup oluştur / düzenle modalı

  async function openGroupModal(existing = null) {
    // Güncel oyuncu listesini çek
    await refresh(true);
    const existingMap = new Map((existing?.members || []).map((m) => [m.key, m]));
    const policy = existing?.policy || {
      follow: true, followDistance: 4, assist: true, crossManagerAssist: true,
      autoRejoinOnRestart: true, recoveryTimeoutSec: 60, staggerMs: 500,
    };

    // Tüm adayları birleştir (canlı + kayıtlı + mevcut grup üyeleri)
    const allPlayers = new Map();
    for (const p of state.players) allPlayers.set(p.key, p);
    for (const m of existing?.members || []) {
      if (!allPlayers.has(m.key)) {
        allPlayers.set(m.key, {
          key: m.key, manager: m.manager, player: m.player,
          characterName: m.characterName || m.player, stage: m.stage || 'Offline',
          serverName: m.serverName || '', level: m.level || 0, className: m.className || '',
        });
      }
    }
    const grouped = new Map();
    for (const p of allPlayers.values()) {
      if (!grouped.has(p.manager)) grouped.set(p.manager, []);
      grouped.get(p.manager).push(p);
    }

    const pickerHtml = [...grouped.entries()].map(([mgr, list]) => `
      <div class="picker-group" data-mgr="${escapeHtml(mgr)}">
        <div class="picker-mgr">${escapeHtml(mgr)} (${list.length})</div>
        ${list.map((p) => {
          const cur = existingMap.get(p.key);
          const isChecked = cur ? 'checked' : '';
          const stageBadge = p.stage === 'InGame' ? 'badge-ok' : '';
          return `<div class="picker-row" data-search="${escapeHtml(`${mgr} ${p.characterName} ${p.player} ${p.serverName} ${p.className}`.toLowerCase())}">
            <input type="checkbox" data-pick="${escapeHtml(p.key)}" data-manager="${escapeHtml(p.manager)}" data-player="${escapeHtml(p.player)}" data-char="${escapeHtml(p.characterName)}" ${isChecked}>
            <div>
              <strong>${escapeHtml(p.characterName)}</strong>
              <span class="muted small">(${escapeHtml(p.player)}${p.level ? ` · Lv ${p.level}` : ''}${p.className ? ` · ${escapeHtml(p.className)}` : ''})</span>
            </div>
            <span class="badge ${stageBadge}">${escapeHtml(p.stage || 'Offline')}</span>
            <input type="text" data-role="${escapeHtml(p.key)}" placeholder="Rol (ops.)" value="${escapeHtml(cur?.role || '')}" maxlength="32">
          </div>`;
        }).join('')}
      </div>`).join('') || '<div class="muted small" style="padding:12px">Henüz eşleştirilmiş veya yüklü karakter bulunamadı.</div>';

    const body = `
      <div class="grid-2" style="gap:12px;margin-bottom:12px">
        <label class="field">Grup Adı
          <input name="name" value="${escapeHtml(existing?.name || '')}" placeholder="Örn: Eslant 8'li Parti" maxlength="64" required>
        </label>
        <label class="field">Not (opsiyonel)
          <input name="note" value="${escapeHtml(existing?.note || '')}" placeholder="Örn: Slotta farm + 2 Priest" maxlength="250">
        </label>
      </div>

      <fieldset>
        <legend>Karakterler <span id="pickCount" class="muted small"></span></legend>
        <div class="inline-form" style="gap:8px;margin-bottom:8px">
          <input id="pickSearch" type="text" placeholder="Karakter, Manager veya sınıf ara..." style="flex:1">
          <select id="pickLeader" name="leaderKey" style="min-width:200px"></select>
        </div>
        <div class="picker-box" id="pickerBox">${pickerHtml}</div>
        <div class="hint" style="margin-top:6px">Farklı Manager süreçlerindeki karakterleri aynı gruba ekleyebilirsiniz. KO partisi en fazla 8 kişiliktir.</div>
      </fieldset>

      <fieldset>
        <legend>Parti &amp; Çapraz-Manager Politikası</legend>
        <div class="form-grid-3">
          <label class="check"><input type="checkbox" name="follow" ${policy.follow ? 'checked' : ''}> Lideri takip et</label>
          <label class="check"><input type="checkbox" name="assist" ${policy.assist ? 'checked' : ''}> Lider hedefine vur (Assist)</label>
          <label class="check"><input type="checkbox" name="crossManagerAssist" ${policy.crossManagerAssist ? 'checked' : ''}> Çapraz-Manager hedef aktar</label>
          <label class="field">Takip Mesafesi (m)
            <input type="number" name="followDistance" min="1" max="30" step="1" value="${policy.followDistance ?? 4}">
          </label>
          <label class="field">Toplu Komut Aralığı (ms)
            <input type="number" name="staggerMs" min="0" max="10000" step="100" value="${policy.staggerMs ?? 500}">
          </label>
          <label class="field">Restart Bekleme (sn)
            <input type="number" name="recoveryTimeoutSec" min="5" max="600" step="5" value="${policy.recoveryTimeoutSec ?? 60}">
          </label>
        </div>
        <label class="check" style="margin-top:8px">
          <input type="checkbox" name="autoRejoinOnRestart" ${policy.autoRejoinOnRestart ? 'checked' : ''}>
          Restart kurtarma süresi dolunca bu partiye otomatik geri dön
        </label>
      </fieldset>
      <fieldset class="fieldset" style="margin-top:10px">
        <legend>Otomatik Noah Dengeleme (Grup İçi Takas)</legend>
        <label class="check">
          <input type="checkbox" name="autoNoahEnabled" ${policy.autoNoah?.enabled ? 'checked' : ''}>
          Noah'ı azalan üyelere zengin üyeden otomatik aktar
        </label>
        <div class="form-grid-3" style="margin-top:8px">
          <label class="field">Takas Modu
            <select name="autoNoahMode">
              <option value="town" ${(policy.autoNoah?.mode || 'town') === 'town' ? 'selected' : ''}>Kasabada Güvenli (Town → Dön)</option>
              <option value="inplace" ${policy.autoNoah?.mode === 'inplace' ? 'selected' : ''}>Yerinde Hızlı (HP ≥ %80, &lt;8m)</option>
            </select>
          </label>
          <label class="field">Alt Eşik (Min Noah)
            <input type="number" name="autoNoahMin" min="0" step="10000" value="${policy.autoNoah?.minGold ?? 50000}">
          </label>
          <label class="field">Hedef Noah
            <input type="number" name="autoNoahTarget" min="1000" step="10000" value="${policy.autoNoah?.targetGold ?? 200000}">
          </label>
        </div>
        <div class="form-grid-3" style="margin-top:8px">
          <label class="field">Gönderen Koruma Eşiği
            <input type="number" name="autoNoahReserve" min="0" step="10000" value="${policy.autoNoah?.donorReserve ?? 350000}">
          </label>
          <label class="field">Soğuma Süresi (sn)
            <input type="number" name="autoNoahCooldown" min="15" max="3600" step="15" value="${policy.autoNoah?.cooldownSec ?? 90}">
          </label>
        </div>
      </fieldset>
    `;

    const saved = await modal({
      title: existing ? `Grubu Düzenle: ${existing.name}` : 'Yeni Parti / Filo Grubu',
      body,
      wide: true,
      submitText: existing ? 'Kaydet' : 'Oluştur',
      onOpen(form) {
        const leaderSel = form.querySelector('#pickLeader');
        const countEl = form.querySelector('#pickCount');
        const searchEl = form.querySelector('#pickSearch');

        function syncLeaderOptions(preferredKey) {
          const checked = [...form.querySelectorAll('input[data-pick]:checked')];
          countEl.textContent = `(${checked.length} seçili)`;
          const cur = preferredKey ?? leaderSel.value;
          if (!checked.length) {
            leaderSel.innerHTML = '<option value="">Lider: önce üye seçin</option>';
            return;
          }
          leaderSel.innerHTML = checked.map((el) => {
            const key = el.dataset.pick;
            const label = `Lider: ${el.dataset.char} (${el.dataset.manager})`;
            return `<option value="${escapeHtml(key)}" ${key === cur ? 'selected' : ''}>${escapeHtml(label)}</option>`;
          }).join('');
        }

        form.querySelector('#pickerBox').addEventListener('change', (e) => {
          if (e.target.matches('input[data-pick]')) syncLeaderOptions();
        });
        searchEl.addEventListener('input', () => {
          const q = searchEl.value.trim().toLowerCase();
          form.querySelectorAll('.picker-row').forEach((row) => {
            row.hidden = !!q && !row.dataset.search.includes(q);
          });
        });
        syncLeaderOptions(existing?.leaderKey || '');
      },
      async onSubmit(form) {
        const name = form.name.value.trim();
        const note = form.note.value.trim();
        const checked = [...form.querySelectorAll('input[data-pick]:checked')];
        if (!checked.length) throw new Error('En az 1 karakter seçmelisiniz');
        const members = checked.map((el) => {
          const key = el.dataset.pick;
          const roleEl = form.querySelector(`input[data-role="${CSS.escape(key)}"]`);
          return {
            manager: el.dataset.manager,
            player: el.dataset.player,
            characterName: el.dataset.char,
            role: roleEl ? roleEl.value.trim() : '',
          };
        });
        const payload = {
          name,
          note,
          leaderKey: form.leaderKey.value || '',
          members,
          policy: {
            follow: form.follow.checked,
            followDistance: Number(form.followDistance.value) || 4,
            assist: form.assist.checked,
            crossManagerAssist: form.crossManagerAssist.checked,
            staggerMs: Number(form.staggerMs.value) || 0,
            recoveryTimeoutSec: Number(form.recoveryTimeoutSec.value) || 60,
            autoRejoinOnRestart: form.autoRejoinOnRestart.checked,
            autoNoah: {
              enabled: form.autoNoahEnabled.checked,
              mode: form.autoNoahMode.value === 'inplace' ? 'inplace' : 'town',
              minGold: Number(form.autoNoahMin.value) || 0,
              targetGold: Number(form.autoNoahTarget.value) || 200000,
              donorReserve: Number(form.autoNoahReserve.value) || 350000,
              cooldownSec: Number(form.autoNoahCooldown.value) || 90,
            },
          },
        };
        if (existing) return api('PUT', `/api/groups/${encodeURIComponent(existing.id)}`, payload);
        return api('POST', '/api/groups', payload);
      },
    });

    if (saved) {
      state.selectedId = saved.id;
      localStorage.setItem(STORAGE_KEY, saved.id);
      toast(existing ? 'Grup güncellendi' : 'Grup oluşturuldu', 'ok');
      await refresh(true);
    }
  }

  // ------------------------------------------------------------------ Toplu komut & Parti kurulumu

  function currentTargets() {
    const g = selectedGroup();
    if (!g) return [];
    if (state.checkedKeys.size > 0) {
      return g.members.filter((m) => state.checkedKeys.has(m.key)).map((m) => ({
        manager: m.manager, player: m.player, characterName: m.characterName,
      }));
    }
    return g.members.map((m) => ({
      manager: m.manager, player: m.player, characterName: m.characterName,
    }));
  }

  async function runBatch(command, args = {}, label = command) {
    const g = selectedGroup();
    if (!g || state.busy) return;
    const targets = currentTargets();
    if (!targets.length) return toast('Hedef karakter yok', 'error');
    const staggerMs = Math.max(0, Math.min(10000, Number($('batchStagger').value) || 0));

    setBusy(true);
    try {
      const res = await api('POST', '/api/fleet/command', {
        groupId: g.id,
        targets,
        command,
        args,
        staggerMs,
      });
      showResults(`Toplu Komut: ${label}`, res);
      toast(`${label}: ${res.okCount}/${res.total} başarılı`, res.failCount ? 'warn' : 'ok');
      await refresh(true);
    } catch (err) {
      toast(err.message, 'error');
    } finally {
      setBusy(false);
    }
  }

  async function runSetupParty({ invite = true, startBot = false, label }) {
    const g = selectedGroup();
    if (!g || state.busy) return;
    setBusy(true);
    try {
      const res = await api('POST', `/api/groups/${encodeURIComponent(g.id)}/setup-party`, { invite, startBot });
      showResults(label, res);
      toast(`${label}: ${res.okCount}/${res.total} başarılı`, res.okCount < res.total ? 'warn' : 'ok');
      await refresh(true);
    } catch (err) {
      toast(err.message, 'error');
    } finally {
      setBusy(false);
    }
  }

  // ------------------------------------------------------------------ Olay dinleyicileri

  $('btnNewGroup').addEventListener('click', () => openGroupModal(null));
  $('btnEmptyNew').addEventListener('click', () => openGroupModal(null));
  $('btnRefresh').addEventListener('click', () => refresh(false));
  $('btnEditGroup').addEventListener('click', () => {
    const g = selectedGroup();
    if (g) openGroupModal(g);
  });
  $('btnDeleteGroup').addEventListener('click', async () => {
    const g = selectedGroup();
    if (!g) return;
    const ok = await confirm(`"${g.name}" grubu silinsin mi? (Karakter ayarları silinmez)`, { title: 'Grubu Sil', danger: true, confirmText: 'Sil' });
    if (!ok) return;
    try {
      await api('DELETE', `/api/groups/${encodeURIComponent(g.id)}`);
      state.selectedId = '';
      state.checkedKeys.clear();
      toast('Grup silindi', 'ok');
      await refresh(true);
    } catch (err) {
      toast(err.message, 'error');
    }
  });

  $('groupList').addEventListener('click', (e) => {
    const li = e.target.closest('li[data-gid]');
    if (!li) return;
    state.selectedId = li.dataset.gid;
    state.checkedKeys.clear();
    localStorage.setItem(STORAGE_KEY, state.selectedId);
    render();
  });

  $('chkAll').addEventListener('change', (e) => {
    const g = selectedGroup();
    if (!g) return;
    state.checkedKeys.clear();
    if (e.target.checked) g.members.forEach((m) => state.checkedKeys.add(m.key));
    render();
  });

  $('memberRows').addEventListener('change', (e) => {
    const chk = e.target.closest('input[data-member-chk]');
    if (!chk) return;
    if (chk.checked) state.checkedKeys.add(chk.dataset.memberChk);
    else state.checkedKeys.delete(chk.dataset.memberChk);
    const g = selectedGroup();
    if (g) renderSelectionInfo(g);
  });

  $('btnSelectOnline').addEventListener('click', () => {
    const g = selectedGroup();
    if (!g) return;
    state.checkedKeys.clear();
    g.members.filter((m) => m.stage === 'InGame').forEach((m) => state.checkedKeys.add(m.key));
    render();
  });

  $('btnSelectClear').addEventListener('click', () => {
    state.checkedKeys.clear();
    render();
  });

  $('btnSetupParty').addEventListener('click', () => runSetupParty({ invite: true, startBot: false, label: 'Tek Tıkla 8\'li Parti Kur' }));
  $('btnSetupPartyBot').addEventListener('click', () => runSetupParty({ invite: true, startBot: true, label: 'Parti Kur + Bot Başlat' }));
  $('btnApplyPolicy').addEventListener('click', () => runSetupParty({ invite: false, startBot: false, label: 'Parti Politikası Uygula' }));

  document.querySelectorAll('button[data-batch]').forEach((btn) => {
    btn.addEventListener('click', async () => {
      const cmd = btn.dataset.batch;
      const args = {};
      if (btn.dataset.enabled !== undefined) args.enabled = btn.dataset.enabled === 'true';
      if (btn.dataset.sit !== undefined) args.sit = btn.dataset.sit === 'true';
      if (cmd === 'logout' || cmd === 'party.leave') {
        const ok = await confirm(`Seçili karakterlerde "${btn.textContent.trim()}" çalıştırılsın mı?`, { title: 'Toplu İşlem Onayı', danger: true });
        if (!ok) return;
      }
      runBatch(cmd, args, btn.textContent.trim());
    });
  });

  $('btnBatchMove').addEventListener('click', () => {
    const x = Number($('moveX').value);
    const z = Number($('moveZ').value);
    if (!Number.isFinite(x) || !Number.isFinite(z) || ($('moveX').value === '' || $('moveZ').value === '')) {
      return toast('Geçerli X ve Z koordinatı girin', 'error');
    }
    runBatch('move.to', { x, z }, `Koordinata Yürü (${x}, ${z})`);
  });

  $('btnClearResults').addEventListener('click', () => {
    $('resultCard').hidden = true;
    $('resultLog').innerHTML = '';
  });

  $('btnGroupDryRun')?.addEventListener('click', async () => {
    const g = selectedGroup();
    const tplId = $('groupTplSelect')?.value;
    if (!g || !tplId) return toast('Önce bir şablon seçin', 'error');
    const targets = currentTargets();
    try {
      const res = await api('POST', `/api/templates/${encodeURIComponent(tplId)}/dry-run`, { groupId: g.id, targets });
      const box = $('groupDryBox');
      box.hidden = false;
      box.innerHTML = `
        <div class="inline-form" style="justify-content:space-between;margin-bottom:6px">
          <strong>Dry-Run (${escapeHtml(res.templateName)}): ${res.eligibleCount}/${res.total} uygun</strong>
          <button type="button" class="btn btn-sm" id="btnCloseGroupDry">Kapat</button>
        </div>
        <div class="result-log">
          ${(res.results || []).map((r) => `
            <div class="result-item ${r.eligible ? 'ok' : 'fail'}">
              <div><strong>${escapeHtml(r.characterName)}</strong> <span class="muted small">(${escapeHtml(r.manager)})</span>
                ${!r.eligible && r.reasons?.length ? `<div class="small text-err">${escapeHtml(r.reasons.join(' · '))}</div>` : ''}
              </div>
              <span class="badge ${r.eligible ? 'badge-ok' : 'badge-err'}">${r.eligible ? 'Uygun' : 'Uygun Değil'}</span>
            </div>`).join('')}
        </div>`;
      $('btnCloseGroupDry')?.addEventListener('click', () => { box.hidden = true; });
    } catch (err) { toast(err.message, 'error'); }
  });

  $('btnGroupRunTpl')?.addEventListener('click', async () => {
    const g = selectedGroup();
    const tplId = $('groupTplSelect')?.value;
    if (!g || !tplId) return toast('Önce bir şablon seçin', 'error');
    const targets = currentTargets();
    const staggerMs = Math.max(0, Math.min(10000, Number($('batchStagger').value) || 0));
    try {
      const res = await api('POST', `/api/templates/${encodeURIComponent(tplId)}/run`, { groupId: g.id, targets, staggerMs });
      toast(`"${res.templateName}" ${res.queued} karakter için kuyruğa alındı`, 'ok');
      await refresh(true);
    } catch (err) { toast(err.message, 'error'); }
  });

  document.querySelectorAll('[data-coin-preset]').forEach((btn) => {
    btn.addEventListener('click', () => { $('tradeCoins').value = btn.dataset.coinPreset; });
  });

  $('btnDoTrade')?.addEventListener('click', async () => {
    const g = selectedGroup();
    if (!g) return;
    const fromKey = $('tradeFrom').value, toKey = $('tradeTo').value;
    const mode = $('tradeMode').value || 'town';
    const coins = Number($('tradeCoins').value) || 0;
    const slotRaw = $('tradeSlot').value;
    const count = Number($('tradeCount').value) || 0;
    if (!fromKey || !toKey || fromKey === toKey) return toast('Farklı gönderen ve alıcı seçin', 'error');
    if (coins <= 0 && slotRaw === '') return toast('Noah miktarı veya çanta yuvası girin', 'error');
    setBusy(true);
    try {
      const res = await api('POST', `/api/groups/${encodeURIComponent(g.id)}/trade`, {
        fromKey, toKey, coins, slot: slotRaw === '' ? undefined : Number(slotRaw), count, mode,
      });
      toast(res.message || 'Takas tamamlandı', 'ok');
      if ($('tradeHistoryBox')) $('tradeHistoryBox').textContent = `Son işlem: ${res.message}`;
      await refresh(true);
    } catch (err) {
      toast(err.message, 'error');
    } finally { setBusy(false); }
  });

  $('btnBalanceNoah')?.addEventListener('click', async () => {
    const g = selectedGroup();
    if (!g) return;
    const mode = $('tradeMode')?.value || g.policy?.autoNoah?.mode || 'town';
    setBusy(true);
    try {
      const res = await api('POST', `/api/groups/${encodeURIComponent(g.id)}/balance-noah`, { mode });
      toast(res.message || 'Dengeleme tamamlandı', res.ok ? 'ok' : 'error');
      if ($('tradeHistoryBox') && res.transfers?.length) {
        $('tradeHistoryBox').textContent = res.transfers.map((t) => t.ok ? t.message : `Hata (${t.from}→${t.to}): ${t.error}`).join(' · ');
      }
      await refresh(true);
    } catch (err) {
      toast(err.message, 'error');
    } finally { setBusy(false); }
  });

  await refresh(false);
})();
