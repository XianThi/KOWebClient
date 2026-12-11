'use strict';

(async () => {
  const { $, escapeHtml, formatNumber, formatDuration, formatDate, toast } = KO;

  const state = {
    managers: new Map(),     // name -> manager (status dahil)
    tab: '',                 // '' = tümü
    sort: { key: 'name', dir: 1 },
    lastUpdate: null,
    renderQueued: false,
  };

  const STORAGE_KEY = 'ko-live-table';

  // ------------------------------------------------------------ Sütunlar

  const pct = (a, b) => (b > 0 ? (a / b) * 100 : 0);
  const fmtPct = (v) => `%${v.toLocaleString('tr-TR', { maximumFractionDigits: 1 })}`;

  // Boş/dolu oranına göre renk sınıfı (dolu: yüksek kötü)
  function fillClass(percentFull) {
    if (percentFull >= 95) return 'text-err';
    if (percentFull >= 85) return 'text-warn';
    if (percentFull >= 70) return 'text-gold';
    return 'text-ok';
  }
  function durabilityClass(p) {
    if (p < 10) return 'text-err';
    if (p < 30) return 'text-warn';
    if (p < 60) return 'text-gold';
    return 'text-ok';
  }
  function stockClass(count, low) {
    if (count <= 0) return 'text-err';
    if (count < low) return 'text-warn';
    return 'text-ok';
  }

  const COLUMNS = [
    { key: 'online', label: 'Online süresi', value: (r) => r.onlineMs, render: (r) => `<strong>${r.onlineMs ? formatDuration(r.onlineMs) : '—'}</strong>
      ${r.stage === 'InGame' ? `<div class="row-actions"><button class="btn btn-sm" data-relog data-key="${escapeHtml(r.key)}">Relog At</button>
        <button class="btn btn-sm btn-danger" data-quit data-key="${escapeHtml(r.key)}">Oyundan Çık</button></div>` : ''}` },
    { key: 'name', label: 'Karakter adı', value: (r) => r.name.toLowerCase(), render: (r) => `<a class="char-name" href="/character.html?manager=${encodeURIComponent(r.manager)}&player=${encodeURIComponent(r.player)}" title="Karakter paneli">${escapeHtml(r.name)}</a>
      <div class="muted small">${escapeHtml(r.serverName || '')}</div>` },
    // Irk, sınıf ve level tek sütunda (level'e göre sıralanır)
    { key: 'level', label: 'Irk · Sınıf · Level', value: (r) => (r.info.level || 0) * 1000 + (r.info.expPercent || 0), render: renderIdentity },
    { key: 'status', label: 'Karakter durumu', value: (r) => r.info.status || r.stage, render: renderStatus },
    { key: 'inventory', label: 'Envanter / Tedarik', value: (r) => r.invFree, render: renderInventory },
    { key: 'equipment', label: 'Ekipman · RPR', value: (r) => r.minDurability, render: renderEquipment },
    // Banka boş yer ve bankadaki Noah tek sütunda (bankadaki Noah'a göre sıralanır)
    { key: 'bank', label: 'Banka', value: (r) => (r.info.bankKnown ? r.info.bankGold : -1), render: renderBank },
    { key: 'gold', label: 'Üzerindeki Noah', value: (r) => r.info.gold || 0, render: (r) => `<span class="num">${formatNumber(r.info.gold)}</span>` },
    // Satış değeri: çantadaki trade edilebilir eşyaların NPC fiyatı (takılı ekipman ve bağlı eşyalar sayılmaz)
    { key: 'sale', label: 'Satış değeri', value: (r) => r.info.saleValue || 0, render: (r) => `<div class="sale-value" title="Çantadaki trade edilebilir eşyaların NPC satış fiyatı">
      <div><span>Premiumsuz</span><b>${formatNumber(r.info.saleValue)}</b></div>
      <div><span>Premiumlu</span><b>${formatNumber(r.info.saleValuePremium)}</b></div></div>` },
    { key: 'target', label: 'Son atak hedefi', value: (r) => r.info.lastTarget || '', render: (r) => r.info.lastTarget ? `${escapeHtml(r.info.lastTarget)}${r.info.lastTargetLevel ? ` · Lv ${r.info.lastTargetLevel}` : ''}` : '—' },
    { key: 'lists', label: 'Listeler', render: (r) => `<div class="list-buttons">
      <button class="btn btn-sm" data-items="equipment" data-key="${escapeHtml(r.key)}">Ekipman (${(r.info.equipment || []).length})</button>
      <button class="btn btn-sm" data-items="inventory" data-key="${escapeHtml(r.key)}">Envanter (${r.info.inventoryCount ?? 0})</button>
      <button class="btn btn-sm" data-items="costume" data-key="${escapeHtml(r.key)}">Kostüm (${r.info.costumeCount ?? 0})</button>
      <button class="btn btn-sm" data-items="magicbag" data-key="${escapeHtml(r.key)}">Magic Bag (${r.info.magicBagCount ?? 0})</button>
      <button class="btn btn-sm" data-items="bank" data-key="${escapeHtml(r.key)}">Banka (${r.info.bankKnown ? r.info.bankCount ?? 0 : '?'})</button>
      <button class="btn btn-sm" data-items="vip" data-key="${escapeHtml(r.key)}">VIP Depo (${r.info.vipStorageKnown ? r.info.vipStorageCount ?? 0 : '?'})</button>
    </div>` },
  ];

  function renderBank(r) {
    const i = r.info;
    if (!i.bankKnown) return '<span class="muted small">Banka açılmadı</span>';
    return `<div class="kv">
      <span>Boş yer</span><span class="${fillClass(pct(i.bankUsed, i.bankTotal))}">${r.bankFree} / ${i.bankTotal}</span>
      <span>Noah</span><span class="text-gold">${formatNumber(i.bankGold)}</span>
    </div><div class="muted small">${formatDate(i.bankCapturedAt)}</div>`;
  }

  function renderIdentity(r) {
    const i = r.info;
    if (!i.race && !i.class && !i.level) return '<span class="muted">—</span>';
    const level = i.level ? `<strong>Lv ${i.level}</strong> <span class="muted small">${fmtPct(i.expPercent || 0)} EXP</span>` : '';
    return `<div class="identity">
      <div>${level}</div>
      <div class="small">${escapeHtml(i.class || '—')}</div>
      <div class="muted small">${escapeHtml(i.race || '')}</div>
    </div>`;
  }

  function renderStatus(r) {
    if (r.info.status) return `<span class="char-status ${escapeHtml(r.info.statusLevel || 'ok')}">${escapeHtml(r.info.status)}</span>`;
    return `<span class="stage stage-${escapeHtml(r.stage)}">${escapeHtml(r.stage)}</span>`;
  }

  function renderInventory(r) {
    const i = r.info;
    const invFull = pct(i.inventoryUsed, i.inventoryTotal);
    const weightFull = pct(i.weight, i.maxWeight);
    return `<div class="kv">
      <span>Envanter boş</span><span class="${fillClass(invFull)}">${r.invFree} / ${i.inventoryTotal || 0}<span class="sub">${fmtPct(invFull)} dolu</span></span>
      <span>Ağırlık</span><span class="${fillClass(weightFull)}">${(i.weight || 0).toLocaleString('tr-TR')} / ${(i.maxWeight || 0).toLocaleString('tr-TR')}<span class="sub">${fmtPct(weightFull)} dolu</span></span>
      <span>HP pot</span><span class="${stockClass(i.hpPotions, 20)}">${formatNumber(i.hpPotions)}</span>
      <span>MP pot</span><span class="${stockClass(i.mpPotions, 20)}">${formatNumber(i.mpPotions)}</span>
      <span>Arrow / Ok</span><span class="${i.arrows ? stockClass(i.arrows, 500) : 'muted'}">${formatNumber(i.arrows)}</span>
      <span>Wolf</span><span class="${i.wolves ? 'text-ok' : 'muted'}">${formatNumber(i.wolves)}</span>
    </div>`;
  }

  function renderEquipment(r) {
    const items = (r.info.equipment || []).filter((e) => e.durability !== undefined);
    if (!items.length) return '<span class="muted small">—</span>';
    return `<div class="equip">${items.map((e) => `
      <div class="equip-item">${KO.icons.item(e.id, KO.icons.fromItem(e, 'equipment', { size: 'xs' }))}<span class="equip-name">${escapeHtml(e.name)}</span><span class="${durabilityClass(e.durability)}">${fmtPct(e.durability)}</span></div>`).join('')}</div>`;
  }

  // ------------------------------------------------------------ Veri

  function collectRows() {
    const rows = [];
    for (const manager of state.managers.values()) {
      if (!manager.online) continue;
      for (const p of manager.status?.players || []) {
        // Yalnızca oyundaki karakterler; ad olarak hesap adı değil oyundaki karakter adı gösterilir
        if (p.stage !== 'InGame') continue;
        const info = p.info || {};
        rows.push({
          key: `${manager.name}\n${p.name}`,
          manager: manager.name,
          managerPid: manager.status?.process?.pid,
          name: info.characterName || p.name,
          player: p.name,
          stage: p.stage,
          serverName: p.serverName || '',
          info,
          onlineMs: info.gameStartedAt ? Date.now() - info.gameStartedAt : 0,
          invFree: Math.max(0, (info.inventoryTotal || 0) - (info.inventoryUsed || 0)),
          bankFree: Math.max(0, (info.bankTotal || 0) - (info.bankUsed || 0)),
          minDurability: Math.min(101, ...(info.equipment || []).map((e) => e.durability ?? 101)),
        });
      }
    }
    return rows;
  }

  // ------------------------------------------------------------ Filtreler

  const RANGES = {
    level: (r) => r.info.level || 0,
    gold: (r) => r.info.gold || 0,
    invFree: (r) => r.invFree,
    bankFree: (r) => (r.info.bankKnown ? r.bankFree : null),
    bankGold: (r) => (r.info.bankKnown ? r.info.bankGold : null),
  };

  function buildRangeInputs() {
    for (const el of document.querySelectorAll('[data-range]')) {
      el.innerHTML = `
        <select data-op><option value="min">≥ En az</option><option value="max">≤ En çok</option></select>
        <input data-limit type="number" min="0" placeholder="Sınır yok">`;
    }
  }

  function rowMatches(r) {
    const query = $('fSearch').value.trim().toLowerCase();
    if (query) {
      const hay = [r.name, r.serverName, r.info.zone, r.info.status, r.stage, r.info.lastTarget, r.info.race, r.info.class, r.manager].join(' ').toLowerCase();
      if (!hay.includes(query)) return false;
    }
    const manager = state.tab || $('fManager').value;
    if (manager && r.manager !== manager) return false;
    if ($('fServer').value && r.serverName !== $('fServer').value) return false;
    if ($('fZone').value && r.info.zone !== $('fZone').value) return false;
    if ($('fRace').value && r.info.race !== $('fRace').value) return false;
    if ($('fClass').value && r.info.class !== $('fClass').value) return false;


    for (const el of document.querySelectorAll('[data-range]')) {
      const limitText = el.querySelector('[data-limit]').value;
      if (limitText === '') continue;
      const value = RANGES[el.dataset.range](r);
      if (value === null) return false;
      const limit = Number(limitText);
      if (el.querySelector('[data-op]').value === 'min' ? value < limit : value > limit) return false;
    }
    return true;
  }

  // Seçim kutularını mevcut değerlerle doldurur (seçili değer korunur).
  function fillSelect(select, values, allText = 'Tümü') {
    const current = select.value;
    const sorted = [...new Set(values.filter(Boolean))].sort((a, b) => a.localeCompare(b, 'tr'));
    const html = `<option value="">${allText}</option>` + sorted.map((v) => `<option value="${escapeHtml(v)}">${escapeHtml(v)}</option>`).join('');
    if (select.dataset.html !== html) {
      select.innerHTML = html;
      select.dataset.html = html;
      select.value = sorted.includes(current) ? current : '';
    }
  }

  // ------------------------------------------------------------ Render

  function scheduleRender() {
    if (state.renderQueued) return;
    state.renderQueued = true;
    setTimeout(() => {
      state.renderQueued = false;
      render();
    }, 250);
  }

  function renderTabs(rows) {
    const online = [...state.managers.values()].filter((m) => m.online).sort((a, b) => a.name.localeCompare(b.name));
    if (state.tab && !online.some((m) => m.name === state.tab)) state.tab = '';
    const count = (name) => rows.filter((r) => !name || r.manager === name).length;
    $('managerTabs').innerHTML = [
      `<button class="btn ${state.tab === '' ? 'active' : ''}" data-tab="">Tümü <span class="count">${count('')}</span></button>`,
      ...online.map((m) => `<button class="btn ${state.tab === m.name ? 'active' : ''}" data-tab="${escapeHtml(m.name)}">${escapeHtml(m.name)} <span class="count">${count(m.name)}</span></button>`),
    ].join('');
    fillSelect($('fManager'), online.map((m) => m.name));
    $('fManager').value = state.tab;
  }

  function renderHead() {
    $('charHead').innerHTML = `<tr>${COLUMNS.map((c) => {
      if (!c.value) return `<th>${c.label}</th>`;
      const sorted = state.sort.key === c.key;
      return `<th class="sortable ${sorted ? 'sorted' : ''}" data-sort="${c.key}">${c.label}${sorted ? (state.sort.dir > 0 ? ' ↑' : ' ↓') : ''}</th>`;
    }).join('')}</tr>`;
  }

  function render() {
    const all = collectRows();
    renderTabs(all);
    fillSelect($('fServer'), all.map((r) => r.serverName));
    fillSelect($('fZone'), all.map((r) => r.info.zone));
    fillSelect($('fRace'), all.map((r) => r.info.race));
    fillSelect($('fClass'), all.map((r) => r.info.class));

    const column = COLUMNS.find((c) => c.key === state.sort.key) || COLUMNS[1];
    const rows = all.filter(rowMatches).sort((a, b) => {
      const va = column.value(a);
      const vb = column.value(b);
      const cmp = typeof va === 'number' && typeof vb === 'number' ? va - vb : String(va).localeCompare(String(vb), 'tr');
      return cmp * state.sort.dir || a.name.localeCompare(b.name);
    });

    const managers = new Set(rows.map((r) => r.manager));
    $('summary').textContent = `${rows.length} / ${all.length} karakter · ${managers.size} Manager`;

    let html = '';
    if ($('fGroup').checked) {
      const groups = new Map();
      for (const r of rows) {
        if (!groups.has(r.manager)) groups.set(r.manager, []);
        groups.get(r.manager).push(r);
      }
      for (const [name, list] of [...groups].sort((a, b) => a[0].localeCompare(b[0]))) {
        const pid = list[0].managerPid ? ` · PID ${list[0].managerPid}` : '';
        html += `<tr class="group-row"><td colspan="${COLUMNS.length}">· ${escapeHtml(name)}${pid} · ${list.length} karakter</td></tr>`;
        html += list.map(rowHtml).join('');
      }
    } else {
      html = rows.map(rowHtml).join('');
    }
    $('charRows').innerHTML = html || `<tr><td colspan="${COLUMNS.length}" class="muted pad">${all.length ? 'Filtreye uyan karakter yok.' : 'Oyunda karakter yok.'}</td></tr>`;
    renderHead();

    state.lastUpdate = Date.now();
    $('lastUpdate').textContent = `Son kontrol: ${new Date(state.lastUpdate).toLocaleTimeString('tr-TR', { hour12: false })} · Manager durum mesajlarıyla (yaklaşık 1 saniyede bir) güncellenir.`;
  }

  function rowHtml(r) {
    return `<tr>${COLUMNS.map((c) => `<td>${c.render(r)}</td>`).join('')}</tr>`;
  }

  // ------------------------------------------------------------ Detaylar

  async function fetchDetails(key) {
    const [manager, name] = key.split('\n');
    const result = await socket.command(manager, 'player.details', { name });
    if (!result.ok) throw new Error(result.error || 'Detaylar alınamadı');
    return result.data;
  }

  async function showItems(key, kind) {
    try {
      const data = await fetchDetails(key);
      const info = data.info || {};
      const titles = { equipment: 'Ekipman', inventory: 'Envanter', costume: 'Kostüm', magicbag: 'Magic Bag', bank: 'Banka', vip: 'VIP Depo' };
      const header = kind === 'bank' && info.bankKnown
        ? `<div class="muted small">Son açılış: ${formatDate(info.bankCapturedAt)} · ${info.bankUsed} / ${info.bankTotal} dolu</div>`
        : '';
      // Eşya kuralları (flag) karakter başına; yüklenemezse pencere kuralsız çizilir
      const [manager] = key.split('\n');
      const rules = await KO.itemRules.load(manager, data.name);
      await KO.alert(`${titles[kind]} · ${data.info?.characterName || data.name}`, `<div data-owner="${escapeHtml(data.info?.characterName || '')}">${header}${await KO.itemWindows.render(kind, info, { rules })}</div>`, { okText: 'Kapat' });
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function showDetails(key) {
    try {
      const data = await fetchDetails(key);
      const i = data.info || {};
      const rows = [
        ['Durum', `${escapeHtml(data.stage)}${i.status ? ` · ${escapeHtml(i.status)}` : ''}`],
        ['Sunucu / Kanal', `${escapeHtml(data.serverName || '-')} · ${escapeHtml(i.zone || '-')}`],
        ['Irk / Sınıf', `${escapeHtml(i.race || '-')} · ${escapeHtml(i.class || '-')}`],
        ['Level', `${i.level || 0} (${fmtPct(i.expPercent || 0)} EXP)`],
        ['HP / MP', `${formatNumber(i.hp)} / ${formatNumber(i.maxHp)} · ${formatNumber(i.mp)} / ${formatNumber(i.maxMp)}`],
        ['Noah', `${formatNumber(i.gold)} · bankada ${i.bankKnown ? formatNumber(i.bankGold) : '?'}`],
        ['Son hedef', escapeHtml(i.lastTarget || '-')],
        ['Proxy', escapeHtml(data.proxyName || '-')],
      ];
      await KO.alert(data.info?.characterName || data.name, `<dl class="info-list">${rows.map(([k, v]) => `<dt>${k}</dt><dd>${v}</dd>`).join('')}</dl>
        <fieldset data-owner="${escapeHtml(i.characterName || '')}"><legend>Ekipman</legend>${await KO.itemWindows.render('equipment', i)}</fieldset>`, { okText: 'Kapat' });
    } catch (err) {
      toast(err.message, true);
    }
  }

  // ------------------------------------------------------------ Olaylar

  function handleMessage(msg) {
    switch (msg.type) {
      case 'snapshot':
        state.managers.clear();
        for (const m of msg.managers) state.managers.set(m.name, m);
        break;
      case 'manager': {
        const existing = state.managers.get(msg.manager.name) || {};
        state.managers.set(msg.manager.name, { ...existing, ...msg.manager });
        break;
      }
      case 'managerRemoved':
        state.managers.delete(msg.manager);
        break;
      case 'status': {
        const m = state.managers.get(msg.manager);
        if (m) m.status = msg.data;
        break;
      }
      default:
        return;
    }
    scheduleRender();
  }

  $('managerTabs').addEventListener('click', (e) => {
    const button = e.target.closest('button[data-tab]');
    if (!button) return;
    state.tab = button.dataset.tab;
    savePrefs();
    render();
  });

  $('fManager').addEventListener('change', () => {
    state.tab = $('fManager').value;
    savePrefs();
    render();
  });

  $('charHead').addEventListener('click', (e) => {
    const th = e.target.closest('th[data-sort]');
    if (!th) return;
    state.sort = state.sort.key === th.dataset.sort ? { key: th.dataset.sort, dir: -state.sort.dir } : { key: th.dataset.sort, dir: 1 };
    savePrefs();
    render();
  });

  $('charRows').addEventListener('click', (e) => {
    const details = e.target.closest('[data-details]');
    if (details) return showDetails(details.dataset.details);
    const items = e.target.closest('[data-items]');
    if (items) return showItems(items.dataset.key, items.dataset.items);
    const relog = e.target.closest('[data-relog], [data-quit]');
    if (relog) return sessionAction(relog.dataset.key, relog.hasAttribute('data-relog'));
  });

  // Relog At: bağlantı kesilip aynı sunucu / karaktere yeniden girilir. Oyundan Çık: bağlantı kesilir, relog yapılmaz.
  async function sessionAction(key, relog) {
    const [manager, name] = key.split('\n');
    const ok = await KO.confirm(relog ? `${name} oyundan çıkıp aynı sunucu ve karaktere yeniden girecek.` : `${name} oyundan çıkacak; otomatik yeniden giriş yapılmayacak.`,
      { title: relog ? 'Relog' : 'Oyundan çık', confirmText: relog ? 'Relog At' : 'Oyundan Çık', danger: !relog });
    if (!ok) return;
    const result = await socket.command(manager, relog ? 'player.relog' : 'player.disconnect', { name });
    toast(result.ok ? (relog ? 'Yeniden giriş başladı' : 'Oyundan çıkıldı') : result.error || 'İşlem başarısız', !result.ok);
  }

  document.querySelector('main').addEventListener('input', (e) => {
    if (e.target.closest('.card')) render();
  });

  $('btnClear').addEventListener('click', () => {
    for (const el of document.querySelectorAll('.filters input')) el.value = '';
    for (const el of document.querySelectorAll('.filters select')) el.selectedIndex = 0;
    $('fGroup').checked = true;
    state.tab = '';
    savePrefs();
    render();
  });

  $('btnRefresh').addEventListener('click', render);

  function savePrefs() {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify({ tab: state.tab, sort: state.sort, group: $('fGroup').checked }));
    } catch { /* yoksay */ }
  }

  function loadPrefs() {
    try {
      const prefs = JSON.parse(localStorage.getItem(STORAGE_KEY)) || {};
      state.tab = prefs.tab || '';
      if (prefs.sort) state.sort = prefs.sort;
      $('fGroup').checked = prefs.group !== false;
    } catch { /* yoksay */ }
  }
  $('fGroup').addEventListener('change', savePrefs);

  // ------------------------------------------------------------ Boss Radarı & Respawn Takipçisi

  let bossSnap = { live: [], soon: [], tracked: [], db: [] };
  let bossDbPopulated = false;

  function fmtCountdown(sec) {
    const abs = Math.abs(Math.round(sec));
    const h = Math.floor(abs / 3600);
    const m = Math.floor((abs % 3600) / 60);
    const s = abs % 60;
    const pad = (n) => String(n).padStart(2, '0');
    const txt = h > 0 ? `${h}:${pad(m)}:${pad(s)}` : `${pad(m)}:${pad(s)}`;
    return sec < 0 ? `-${txt} (geçti)` : txt;
  }

  function renderBossRadar() {
    const sumEl = $('bossRadarSummary');
    const liveEl = $('bossLiveList');
    const trackEl = $('bossTrackedList');
    if (!sumEl || !liveEl || !trackEl) return;

    const now = Date.now();
    const live = bossSnap.live || [];
    const tracked = (bossSnap.tracked || []).map((t) => ({
      ...t,
      remainingSec: Math.round((Number(t.respawnAt) - now) / 1000),
    }));
    const soonCount = tracked.filter((t) => t.remainingSec <= 600).length;

    sumEl.textContent = `${live.length} canlı · ${tracked.length} takip edilen${soonCount ? ` · ${soonCount} yakında (≤10 dk)` : ''}`;

    if (live.length) {
      liveEl.innerHTML = live.map((b) => `
        <span class="pill" style="background:#7f1d1d;color:#fecaca;border:1px solid #ef4444;padding:4px 8px;border-radius:6px;font-size:12px">
          <b>CANLI: ${KO.escapeHtml(b.name)}</b> · ${KO.escapeHtml(b.zoneName || '')} (${Math.round(b.x)}, ${Math.round(b.z)}) · gören: ${KO.escapeHtml(b.observer || b.player)}
        </span>`).join('');
    } else {
      liveEl.innerHTML = '';
    }

    if (tracked.length) {
      trackEl.innerHTML = tracked.map((t) => {
        const isSoon = t.remainingSec <= 600;
        const style = isSoon
          ? 'background:#78350f;color:#fde68a;border:1px solid #f59e0b'
          : 'background:var(--surface-2, #1e293b);color:var(--text, #e2e8f0);border:1px solid var(--border, #334155)';
        return `
          <span class="pill" style="${style};padding:4px 8px;border-radius:6px;font-size:12px;display:inline-flex;align-items:center;gap:6px">
            <b>${KO.escapeHtml(t.name)}</b>
            <span>${KO.escapeHtml(t.zone || '')}</span>
            <span style="font-family:monospace">${fmtCountdown(t.remainingSec)}</span>
            <button type="button" data-boss-del="${KO.escapeHtml(t.id)}" title="Kaydı sil" style="background:none;border:none;color:inherit;cursor:pointer;padding:0 2px;font-weight:bold">×</button>
          </span>`;
      }).join('');
    } else if (!live.length) {
      trackEl.innerHTML = '<span class="muted small">Canlı tespit veya aktif respawn sayacı yok.</span>';
    } else {
      trackEl.innerHTML = '';
    }

    if (!bossDbPopulated && Array.isArray(bossSnap.db) && bossSnap.db.length) {
      const dl = $('bossDbList');
      if (dl) {
        dl.innerHTML = bossSnap.db.map((b) => `<option value="${KO.escapeHtml(b.name)}">${KO.escapeHtml(b.zone)} (${Math.round(b.respawnSec / 60)} dk)</option>`).join('');
        bossDbPopulated = true;
      }
    }
  }

  async function fetchBosses() {
    try {
      bossSnap = await KO.api('GET', '/api/bosses');
      renderBossRadar();
    } catch { /* yoksay */ }
  }

  $('bossManualForm')?.addEventListener('submit', async (e) => {
    e.preventDefault();
    const name = ($('bossNameInput')?.value || '').trim();
    const zone = ($('bossZoneInput')?.value || '').trim();
    if (!name) return;
    try {
      const res = await KO.api('POST', '/api/bosses', { name, zone: zone || undefined });
      bossSnap = res.snapshot || bossSnap;
      $('bossNameInput').value = '';
      $('bossZoneInput').value = '';
      renderBossRadar();
      toast(`${name} ölüm kaydı eklendi`);
    } catch (err) {
      toast(err.message || 'Boss kaydı eklenemedi', true);
    }
  });

  $('bossTrackedList')?.addEventListener('click', async (e) => {
    const btn = e.target.closest('[data-boss-del]');
    if (!btn) return;
    try {
      const res = await KO.api('DELETE', `/api/bosses/${encodeURIComponent(btn.dataset.bossDel)}`);
      bossSnap = res.snapshot || bossSnap;
      renderBossRadar();
    } catch (err) {
      toast(err.message || 'Silinemedi', true);
    }
  });

  // ------------------------------------------------------------ Başlat

  buildRangeInputs();
  loadPrefs();
  await KO.init('live');
  fetchBosses();
  setInterval(fetchBosses, 5000);
  const socket = KO.socket({
    onMessage: handleMessage,
    onState: (online) => {
      const el = $('navExtra');
      el.textContent = online ? 'Canlı' : 'Bağlantı yok';
      el.className = online ? 'conn conn-on' : 'conn conn-off';
    },
  });
  // Online süreleri ve boss geri sayımları saniyede bir ilerlesin.
  setInterval(() => {
    renderBossRadar();
    if (!document.querySelector('.modal-backdrop')) scheduleRender();
  }, 1000);
})();
