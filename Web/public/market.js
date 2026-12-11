'use strict';

// Pazarlar: karakterin çevresindeki satış / alış pazarları (Manager player.world -> merchant), vitrinler, açılan satış
// pazarının tam listesi (adet + fiyat), satın alma, kendi satış pazarını kurma ve tüm eşyalarda arama.
// Açılan pazar listeleri bu sayfada (oturum boyunca) hatırlanır; arama vitrin + hatırlanan listelerde yapılır.

(async () => {
  const { $, escapeHtml, toast, formatNumber } = KO;
  const params = new URLSearchParams(location.search);
  const managerName = params.get('manager') || '';
  const playerName = params.get('player') || '';

  const state = {
    player: null,
    merchant: null,     // player.world -> merchant
    position: null,
    inventory: [],      // player.details -> info.inventory (kendi pazarına koymak için)
    tab: 'sell',
    search: '',
    stalls: new Map(),  // sahip id -> { name, title, items, seenAt }  (açılmış pazarların son listesi)
    key: '',
  };

  async function action(name, args = {}) {
    const result = await socket.command(managerName, 'player.action', { name: playerName, action: name, args });
    if (!result.ok) {
      toast(/Bilinmeyen komut|Bilinmeyen eylem/.test(result.error || '')
        ? 'Manager sürümü eski: Manager süreçleri sayfasında Güncelle ile yeni sürüme geçirin' : result.error || 'Eylem başarısız', true);
      return null;
    }
    return result.data;
  }

  const fold = (text) => String(text || '').toLocaleLowerCase('tr-TR');
  const fmt1 = (v) => (v == null ? '—' : Number(v).toLocaleString('tr-TR', { maximumFractionDigits: 1 }));
  const icon = (id, opts = {}) => `<span class="ko-slot mk-slot">${KO.icons.item(id, { context: 'inventory', size: 'sm', ...opts })}</span>`;
  const owner = (m) => m.name || `#${m.id}`;

  // Arama: eşya adı, oyuncu adı ya da başlık
  function matches(m, items) {
    const q = fold(state.search).trim();
    if (!q) return { ok: true, hits: new Set() };
    const hits = new Set(items.filter((x) => fold(x.name).includes(q)).map((x) => x.id));
    return { ok: hits.size > 0 || fold(owner(m)).includes(q) || fold(m.title).includes(q), hits };
  }

  // Pazarın bilinen eşyaları: açılmış listesi varsa o (fiyatlı), yoksa vitrin
  function knownItems(m) {
    const stall = state.stalls.get(m.id);
    return stall ? stall.items : (m.vitrine || []).map((x) => ({ ...x, price: null }));
  }

  // ------------------------------------------------------------ Liste

  function renderBoard() {
    const list = state.merchant?.list || [];
    const sell = list.filter((m) => !m.buying), buy = list.filter((m) => m.buying);
    $('mkCount').textContent = `${sell.length} satış · ${buy.length} alış`;
    document.querySelectorAll('#mkTabs button').forEach((b) => {
      const n = b.dataset.tab === 'sell' ? sell.length : b.dataset.tab === 'buy' ? buy.length : null;
      b.textContent = `${{ sell: 'Satış pazarları', buy: 'Alış pazarları', items: 'Tüm eşyalar' }[b.dataset.tab]}${n == null ? '' : ` (${n})`}`;
      b.classList.toggle('active', b.dataset.tab === state.tab);
    });
    const box = $('mkList');
    if (state.player?.stage !== 'InGame') {
      box.innerHTML = '<div class="mk-empty">Karakter oyunda değil</div>';
      return;
    }
    if (state.tab === 'items') return renderItems(list, box);
    const rows = (state.tab === 'sell' ? sell : buy)
      .map((m) => ({ m, items: knownItems(m) }))
      .map((x) => ({ ...x, match: matches(x.m, x.items) }))
      .filter((x) => x.match.ok)
      .sort((a, b) => (a.m.distance ?? 1e9) - (b.m.distance ?? 1e9));
    if (!rows.length) {
      box.innerHTML = `<div class="mk-empty">${state.search ? 'Aramaya uyan pazar yok' : state.tab === 'sell' ? 'Çevrede satış pazarı yok' : 'Çevrede alış pazarı yok'}</div>`;
      return;
    }
    box.innerHTML = rows.map(({ m, items, match }) => {
      const stall = state.stalls.get(m.id);
      const near = (m.distance ?? 99) <= 9.5;
      return `<div class="mk-card${m.self ? ' self' : ''}">
        <div class="mk-card-head">
          <span class="mk-kind ${m.buying ? 'buy' : 'sell'}">${m.buying ? 'Alış' : 'Satış'}</span>
          <span class="mk-owner">${escapeHtml(owner(m))}</span>
          ${m.title ? `<span class="mk-title-text">“${escapeHtml(m.title)}”</span>` : ''}
          <span class="mk-meta">${m.distance != null ? `${fmt1(m.distance)} m` : ''}${m.position ? ` · ${fmt1(m.position[0])}, ${fmt1(m.position[2])}` : ''}
            ${stall ? ` · liste ${new Date(stall.seenAt).toLocaleTimeString('tr-TR', { hour12: false })}` : m.previewKnown ? ' · vitrin' : ' · vitrin bilinmiyor'}</span>
        </div>
        <div class="mk-actions">
          ${!m.self && !m.previewKnown ? `<button class="cp-btn" data-preview="${m.id}" ${near ? '' : 'disabled title="Vitrin 10 m içinden istenir"'}>Vitrin</button>` : ''}
          ${!m.self && !m.buying ? `<button class="cp-btn primary" data-visit="${m.id}">Git ve aç</button>` : ''}
        </div>
        <div class="mk-vitrine">${items.length ? items.map((x) => `<span class="${match.hits.has(x.id) ? 'mk-hit' : ''}" title="${escapeHtml(x.name || '')}${x.price != null ? ` · ${formatNumber(x.price)} Noah` : ''}">${icon(x.id, { count: x.count > 1 ? x.count : undefined })}</span>`).join('')
          : `<span class="muted small">${m.buying ? 'Alış pazarı: vitrin yaklaşınca gelir' : 'Vitrin yaklaşınca gelir (fiyat ve adet için Git ve aç)'}</span>`}</div>
      </div>`;
    }).join('');
  }

  // Tüm eşyalar: her pazardaki bilinen eşya tek satır; fiyat yalnız açılmış listelerde bilinir
  function renderItems(list, box) {
    const q = fold(state.search).trim();
    const rows = [];
    for (const m of list) {
      for (const x of knownItems(m)) {
        if (q && !fold(x.name).includes(q) && !fold(owner(m)).includes(q) && !fold(m.title).includes(q)) continue;
        rows.push({ m, x });
      }
    }
    rows.sort((a, b) => fold(a.x.name).localeCompare(fold(b.x.name), 'tr') || (a.x.price ?? Infinity) - (b.x.price ?? Infinity));
    if (!rows.length) {
      box.innerHTML = `<div class="mk-empty">${q ? 'Aramaya uyan eşya yok' : 'Bilinen pazar eşyası yok'}</div>`;
      return;
    }
    box.innerHTML = `<table class="mk-table"><thead><tr><th></th><th>Eşya</th><th>Pazar</th><th class="num">Adet</th><th class="num">Birim fiyat</th><th></th></tr></thead><tbody>
      ${rows.map(({ m, x }) => `<tr>
        <td class="icon">${icon(x.id)}</td>
        <td>${escapeHtml(x.name || `#${x.id}`)}</td>
        <td><span class="mk-kind ${m.buying ? 'buy' : 'sell'}">${m.buying ? 'Alış' : 'Satış'}</span> ${escapeHtml(owner(m))}
          <span class="muted small">${m.distance != null ? `${fmt1(m.distance)} m` : ''}</span></td>
        <td class="num">${x.count != null ? formatNumber(x.count) : '—'}</td>
        <td class="num">${x.price != null ? `<span class="mk-price">${formatNumber(x.price)}</span>` : '<span class="muted">açılınca</span>'}</td>
        <td class="act">${!m.self && !m.buying ? `<button class="cp-btn" data-visit="${m.id}">Git ve aç</button>` : ''}</td>
      </tr>`).join('')}</tbody></table>`;
  }

  // ------------------------------------------------------------ Açık pazar

  function renderVisit() {
    const v = state.merchant?.visit || {};
    $('mkVisitStatus').textContent = v.status || '';
    const m = (state.merchant?.list || []).find((x) => x.id === v.ownerId);
    if (!v.stage) {
      $('mkVisit').innerHTML = '<div class="muted small">Açık pazar yok. Listeden bir satış pazarında “Git ve aç”.</div>';
      return;
    }
    const gold = state.player?.info?.gold ?? 0;
    const rows = Array.from({ length: 12 }, (_, slot) => (v.items || []).find((x) => x.slot === slot));
    $('mkVisit').innerHTML = `<div class="mk-inline"><b class="mk-owner">${escapeHtml(m ? owner(m) : `#${v.ownerId}`)}</b>
        ${m?.title ? `<span class="mk-title-text">“${escapeHtml(m.title)}”</span>` : ''}<span class="cp-fill"></span>
        <span class="muted small">Noah: <span class="mk-price">${formatNumber(gold)}</span></span>
        <button class="cp-btn" data-leave>Kapat</button></div>
      ${v.stage === 'open' ? `<div class="mk-stall">${rows.map((x, slot) => x
        ? `<div class="mk-stall-row" data-buy="${slot}" title="Satın al">${icon(x.id, { count: x.count > 1 ? x.count : undefined })}
            <div><div class="name">${escapeHtml(x.name || `#${x.id}`)}</div><div class="price">${formatNumber(x.price)} Noah</div>
            <div class="count">${formatNumber(x.count)} adet</div></div></div>`
        : '<div class="mk-stall-row empty"><span class="ko-slot mk-slot vacant"></span><div class="muted small">boş</div></div>').join('')}</div>`
        : `<div class="muted small">${escapeHtml(v.status || '')}</div>`}`;
  }

  async function buy(slot) {
    const v = state.merchant?.visit || {};
    const x = (v.items || []).find((r) => r.slot === slot);
    if (!x) return;
    const gold = state.player?.info?.gold ?? 0;
    const max = Math.max(1, Math.min(x.count, Math.floor(gold / Math.max(1, x.price))));
    const value = x.count > 1 ? await KO.prompt({
      title: `${x.name} satın al`, label: `Adet (en fazla ${formatNumber(Math.min(x.count, max))})`, value: '1', type: 'number',
      hint: `Birim fiyat ${formatNumber(x.price)} Noah · Üzerindeki ${formatNumber(gold)} Noah`, submitText: 'Satın al',
    }) : (await KO.confirm(`${x.name} · ${formatNumber(x.price)} Noah`, { title: 'Satın al', confirmText: 'Satın al' }) ? '1' : null);
    if (value == null) return;
    const count = Math.max(1, Math.min(x.count, Math.floor(Number(value) || 1)));
    if (await action('merchant.buy', { slot, count })) toast(`${x.name} x${count} için istek gönderildi`);
  }

  // ------------------------------------------------------------ Kendi pazarım

  function renderOwn() {
    const o = state.merchant?.own || {};
    $('mkOwnStatus').textContent = o.status || '';
    const box = $('mkOwn');
    if (!o.stage) {
      box.innerHTML = `<div class="muted small">Satış pazarı kapalı. Açınca çantadaki eşyaları fiyat vererek koyar, başlıkla yayınlarsın.</div>
        <div class="mk-inline"><button class="cp-btn primary" data-own="open">Satış pazarı aç</button></div>
        <div class="muted small">Alış pazarı (buying merchant) açma paketi doğrulanmadığı için desteklenmez.</div>`;
      return;
    }
    const rows = Array.from({ length: 12 }, (_, slot) => (o.items || []).find((x) => x.slot === slot));
    const draft = o.stage === 'draft';
    const listed = new Map();
    for (const x of o.items || []) listed.set(x.inventorySlot, (listed.get(x.inventorySlot) || 0) + x.count);
    box.innerHTML = `<div class="mk-inline"><span class="mk-kind sell">${{ opening: 'açılıyor', draft: 'hazırlanıyor', selling: 'satışta' }[o.stage] || o.stage}</span>
        ${o.title ? `<span class="mk-title-text">“${escapeHtml(o.title)}”</span>` : ''}<span class="cp-fill"></span>
        <button class="cp-btn" data-own="close">Pazarı kapat</button></div>
      <div class="mk-stall">${rows.map((x, slot) => x
        ? `<div class="mk-stall-row" ${draft ? `data-remove="${slot}" title="Pazardan kaldır"` : ''}>${icon(x.id, { count: x.count > 1 ? x.count : undefined })}
            <div><div class="name">${escapeHtml(x.name || `#${x.id}`)}</div><div class="price">${formatNumber(x.price)} Noah</div>
            <div class="count">${formatNumber(x.count)} adet</div></div></div>`
        : '<div class="mk-stall-row empty"><span class="ko-slot mk-slot vacant"></span><div class="muted small">boş</div></div>').join('')}</div>
      ${draft ? `<div class="muted small">Çantadan eşyaya tıkla: adet ve fiyat sorulur. Pazardaki eşyaya tıklayınca kaldırılır.</div>
        <div class="mk-bag">${Array.from({ length: 28 }, (_, i) => {
          const it = state.inventory.find((x) => x.index === i);
          const left = it ? Math.max(1, it.count || 1) - (listed.get(i) || 0) : 0;
          return it && left > 0 ? `<span data-add="${i}" title="Pazara koy">${icon(it.id, { count: it.count > 1 ? left : undefined, flag: it.flag, durability: it.durability })}</span>`
            : '<span class="ko-slot mk-slot vacant"></span>';
        }).join('')}</div>
        <div class="mk-inline"><input type="text" id="mkOwnTitle" maxlength="48" placeholder="Pazar başlığı" value="${escapeHtml(o.title || '')}">
          <button class="cp-btn primary" data-own="publish">Pazarı aç</button></div>` : ''}`;
  }

  async function addItem(slot) {
    const it = state.inventory.find((x) => x.index === slot);
    if (!it) return;
    const listed = (state.merchant?.own?.items || []).filter((x) => x.inventorySlot === slot).reduce((a, x) => a + x.count, 0);
    const left = Math.max(1, it.count || 1) - listed;
    const name = it.name || `#${it.id}`;
    const result = await KO.modal({
      title: `${name} pazara koy`, submitText: 'Pazara koy',
      body: `<label class="field">Birim fiyat (Noah)<input name="price" type="number" min="1" max="4294967295" value="1000" required></label>
        ${left > 1 ? `<label class="field">Adet (en fazla ${left})<input name="count" type="number" min="1" max="${left}" value="${left}" required></label>` : ''}`,
      onSubmit: (form) => ({ price: Number(form.price.value), count: form.count ? Number(form.count.value) : 1 }),
    });
    if (!result) return;
    await action('merchant.add', { slot, price: result.price, count: result.count });
  }

  // ------------------------------------------------------------ Veri

  function remember() {
    // Açık pazarın listesi hatırlanır: Tüm eşyalar ve aramada fiyatlı satır olarak kalır
    const v = state.merchant?.visit;
    if (v?.stage !== 'open' || !v.ownerId) return;
    const m = (state.merchant.list || []).find((x) => x.id === v.ownerId);
    state.stalls.set(v.ownerId, { items: v.items || [], seenAt: Date.now(), name: m?.name, title: m?.title });
  }

  function renderAll() {
    renderBoard();
    renderVisit();
    renderOwn();
  }

  async function pollWorld() {
    if (state.player?.stage === 'InGame' && !document.hidden) {
      const result = await socket.command(managerName, 'player.world', { name: playerName });
      if (result.ok) {
        state.merchant = result.data.merchant || { list: [], visit: {}, own: {} };
        if (!result.data.merchant) $('mkSub').textContent = 'Manager pazar verisi göndermiyor: Manager süreçleri sayfasında Güncelle';
        remember();
        const key = JSON.stringify([state.merchant, state.search, state.tab, state.inventory, state.player?.info?.gold]);
        // Fare bir eşya ikonundayken (tooltip açık) yeniden çizim en fazla 2 sn ertelenir
        const hovering = !!document.querySelector('.mk-layout .ko-icon:hover');
        if (!hovering) state.deferredAt = 0;
        else if (!state.deferredAt) state.deferredAt = Date.now();
        if (key !== state.key && (!hovering || Date.now() - state.deferredAt > 2000)) {
          state.key = key;
          state.deferredAt = 0;
          renderAll();
        }
      }
    }
    setTimeout(pollWorld, 1000);
  }

  async function pollInventory() {
    if (state.player?.stage === 'InGame' && !document.hidden && state.merchant?.own?.stage === 'draft') {
      const result = await socket.command(managerName, 'player.details', { name: playerName });
      if (result.ok) state.inventory = result.data.info?.inventory || [];
    }
    setTimeout(pollInventory, 2000);
  }

  // ------------------------------------------------------------ Olaylar

  $('mkTabs').addEventListener('click', (e) => {
    const b = e.target.closest('[data-tab]');
    if (!b) return;
    state.tab = b.dataset.tab;
    renderBoard();
  });
  $('mkSearch').addEventListener('input', (e) => {
    state.search = e.target.value;
    renderBoard();
  });
  document.querySelector('.mk-layout').addEventListener('click', async (e) => {
    const t = e.target.closest('[data-preview], [data-visit], [data-leave], [data-buy], [data-own], [data-add], [data-remove]');
    if (!t) return;
    const d = t.dataset;
    if (d.preview) await action('merchant.preview', { id: Number(d.preview) });
    else if (d.visit) {
      if (await action('merchant.visit', { id: Number(d.visit) })) toast('Pazara gidiliyor');
    } else if (t.hasAttribute('data-leave')) await action('merchant.leave');
    else if (d.buy) await buy(Number(d.buy));
    else if (d.add) await addItem(Number(d.add));
    else if (d.remove) await action('merchant.remove', { merchantSlot: Number(d.remove) });
    else if (d.own === 'open') await action('merchant.open');
    else if (d.own === 'publish') await action('merchant.publish', { title: $('mkOwnTitle').value.trim() });
    else if (d.own === 'close' && await KO.confirm('Pazar kapatılacak; satılmayan eşyalar çantada kalır.', { title: 'Pazarı kapat', confirmText: 'Kapat', danger: true })) await action('merchant.close');
    state.key = '';
  });

  function handleMessage(msg) {
    let status = null;
    if (msg.type === 'snapshot') status = msg.managers.find((m) => m.name === managerName)?.status;
    else if (msg.type === 'status' && msg.manager === managerName) status = msg.data;
    else if (msg.type === 'manager' && msg.manager.name === managerName) status = msg.manager.status;
    if (!status) return;
    state.player = (status.players || []).find((p) => p.name === playerName) || null;
    const info = state.player?.info || {};
    $('mkTitle').textContent = `${info.characterName || playerName} · Pazarlar`;
    $('mkManager').textContent = `${managerName} · ${playerName}`;
    if (!/Güncelle/.test($('mkSub').textContent)) {
      $('mkSub').textContent = state.player ? (state.player.stage === 'InGame' ? `${info.zone || ''} · ${formatNumber(info.gold)} Noah` : 'Karakter oyunda değil') : 'Karakter bu Manager\'da yüklü değil';
    }
  }

  if (!managerName || !playerName) {
    $('mkSub').textContent = 'Adreste manager ve player parametresi gerekli';
    return;
  }
  $('mkBack').href = `/character.html?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`;
  await KO.init('live');
  const socket = KO.socket({
    onMessage: handleMessage,
    onState: (online) => {
      const el = $('navExtra');
      el.textContent = online ? 'Canlı' : 'Bağlantı yok';
      el.className = online ? 'conn conn-on' : 'conn conn-off';
    },
  });
  renderAll();
  pollWorld();
  pollInventory();
})();
