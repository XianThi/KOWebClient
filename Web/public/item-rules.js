'use strict';

// Eşya kuralları (flag) — oyundaki karakter başına; karakterler arası kopyalanabilir.
// Her kural: toplama (pickup) + son işlem (keep | sell | protect | warehouse | delete). Manager bu ayarları ileride uygular.
// Eşya pencerelerinde: yuvanın sağ üstünde iki nokta (sol: toplama, sağ: son işlem), tooltip'te kural satırları,
// yuvaya tıklayınca düzenleyici, pencere üstünde karakterler arası kopyalama.
(() => {
  const { api, escapeHtml, toast } = KO;

  const DISPOSITION_TEXT = { keep: 'Envanterde tut', sell: 'NPC’ye sat', protect: 'Satıştan koru', warehouse: 'Bankaya bırak', delete: 'Sil' };
  const states = new Map(); // "manager\nplayer" -> { manager, player, serverName, characterName, set, rules: Map }

  const stateKey = (manager, player) => `${manager}\n${player}`;

  function adopt(state, set) {
    state.set = set;
    state.rules = new Map((set?.rules || []).map((r) => [r.itemId, r]));
  }

  // Canlı karakterin kurallarını yükler; hata/oyunda değilse null (pencereler kuralsız çizilir)
  async function load(manager, player) {
    try {
      const data = await api('GET', `/api/item-rules/live?manager=${encodeURIComponent(manager)}&player=${encodeURIComponent(player)}`);
      const state = { manager, player, serverName: data.serverName, characterName: data.characterName };
      adopt(state, data.set);
      states.set(stateKey(manager, player), state);
      return state;
    } catch {
      return null;
    }
  }

  // Yuva kodu: "pickup|sell" (kural yoksa "none|none")
  const ruleCode = (rule) => (rule ? `${rule.pickup ? 'pickup' : 'ignore'}|${rule.disposition === 'keep' ? 'none' : rule.disposition}` : 'none|none');

  function dotsHtml(rule) {
    const [left, right] = ruleCode(rule).split('|');
    return `<span class="ko-rule-dots" aria-hidden="true"><i data-k="${left}"></i><i data-k="${right}"></i></span>`;
  }

  // Tooltip satırları (önceki web projesi itemRules)
  function lines(code) {
    if (!code || code === 'none|none') return [];
    const [left, right] = code.split('|');
    const out = [left === 'pickup' ? 'Toplama kuralında' : 'Toplama kuralında · Toplama kapalı'];
    const label = { sell: 'Satış kuralında', delete: 'Silme kuralında', warehouse: 'Banka kuralında', protect: 'Satıştan koruma kuralında' }[right];
    if (label) out.push(label + (left === 'ignore' && ['sell', 'delete', 'warehouse'].includes(right) ? ' · Otomatik son işlem pasif' : ''));
    return out;
  }

  function toolbarHtml(state) {
    if (!state) return '';
    return `<div class="ko-rule-bar"><span>Eşya kuralları · <b class="ko-rule-count">${state.rules.size}</b></span>
      <button type="button" data-rule-action="copy-panel">Kopyala</button></div>
      <div class="ko-rule-copy" hidden></div><div class="ko-rule-editor" hidden></div>`;
  }

  const windowState = (win) => states.get(stateKey(win.dataset.manager, win.dataset.player));

  // Kural değişince açık pencerelerdeki aynı karakterin yuvaları güncellenir
  function refresh(state) {
    for (const win of document.querySelectorAll('.ko-window[data-manager]')) {
      if (windowState(win) !== state) continue;
      const count = win.querySelector('.ko-rule-count');
      if (count) count.textContent = String(state.rules.size);
      for (const slot of win.querySelectorAll('.ko-slot[data-item-id]')) {
        const rule = state.rules.get(Number(slot.dataset.itemId));
        slot.dataset.rule = ruleCode(rule);
        slot.querySelector('.ko-rule-dots')?.remove();
        slot.insertAdjacentHTML('beforeend', dotsHtml(rule));
      }
    }
  }

  async function ensureSet(state) {
    if (state.set) return state.set;
    adopt(state, await api('POST', '/api/item-rules/sets', { manager: state.manager, player: state.player }));
    return state.set;
  }

  function openEditor(win, slot) {
    const state = windowState(win);
    const editor = win.querySelector('.ko-rule-editor');
    if (!state || !editor) return;
    win.querySelectorAll('.ko-slot.selected').forEach((s) => s.classList.remove('selected'));
    slot.classList.add('selected');
    const itemId = Number(slot.dataset.itemId);
    const rule = state.rules.get(itemId);
    const options = (values, current) => values.map(([v, t]) => `<option value="${v}"${v === current ? ' selected' : ''}>${escapeHtml(t)}</option>`).join('');
    editor.innerHTML = `<div class="ko-rule-title">${escapeHtml(slot.dataset.itemName || `#${itemId}`)}</div>
      <label>Toplama <select data-rule-field="pickup">${options([['true', 'Topla'], ['false', 'Toplama']], String(rule ? rule.pickup : true))}</select></label>
      <label>Son işlem <select data-rule-field="disposition">${options(Object.entries(DISPOSITION_TEXT), rule?.disposition ?? 'keep')}</select></label>
      <div class="ko-rule-buttons"><button type="button" data-rule-action="save">Kaydet</button>
      <button type="button" data-rule-action="remove"${rule ? '' : ' disabled'}>Kuralı kaldır</button></div>`;
    editor.dataset.itemId = String(itemId);
    editor.hidden = false;
  }

  async function save(win, remove) {
    const state = windowState(win);
    const editor = win.querySelector('.ko-rule-editor');
    const itemId = Number(editor.dataset.itemId);
    try {
      const set = await ensureSet(state);
      const path = `/api/item-rules/sets/${encodeURIComponent(set.id)}/items/${itemId}`;
      const updated = remove
        ? await api('DELETE', path)
        : await api('PUT', path, {
          pickup: editor.querySelector('[data-rule-field="pickup"]').value === 'true',
          disposition: editor.querySelector('[data-rule-field="disposition"]').value,
        });
      adopt(state, updated);
      refresh(state);
      openEditor(win, win.querySelector(`.ko-slot.selected`) || win.querySelector(`.ko-slot[data-item-id="${itemId}"]`));
      toast(remove ? 'Kural kaldırıldı' : 'Kural kaydedildi');
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function openCopy(win) {
    const state = windowState(win);
    const panel = win.querySelector('.ko-rule-copy');
    if (!panel.hidden) {
      panel.hidden = true;
      return;
    }
    let sets = [];
    try {
      sets = (await api('GET', '/api/item-rules/sets')).filter((s) => s.id !== state.set?.id);
    } catch (err) {
      return toast(err.message, true);
    }
    const options = sets.map((s) => `<option value="${escapeHtml(s.id)}">${escapeHtml(`${s.characterName} · ${s.serverName} (${s.count})${s.owner ? ` · ${s.owner}` : ''}`)}</option>`).join('');
    panel.innerHTML = sets.length
      ? `<label>Yön <select data-copy="direction"><option value="in">Seçilen karakterden bu karaktere</option><option value="out">Bu karakterden seçilen karaktere</option></select></label>
        <label>Karakter <select data-copy="set">${options}</select></label>
        <label>Yöntem <select data-copy="mode"><option value="replace">Üzerine yaz (hedefi aynısı yap)</option><option value="merge">Birleştir (hedefte olmayanları ekle, aynıları güncelle)</option></select></label>
        <div class="ko-rule-buttons"><button type="button" data-rule-action="copy">Kopyala</button></div>`
      : '<div class="ko-window-note">Kopyalanabilecek başka karakter kuralı yok. Diğer karakterin pencere(ler)inden kural kaydedince burada görünür.</div>';
    panel.hidden = false;
  }

  async function copy(win) {
    const state = windowState(win);
    const panel = win.querySelector('.ko-rule-copy');
    const direction = panel.querySelector('[data-copy="direction"]').value;
    const other = panel.querySelector('[data-copy="set"]').value;
    const mode = panel.querySelector('[data-copy="mode"]').value;
    try {
      const own = await ensureSet(state);
      const [from, to] = direction === 'in' ? [other, own.id] : [own.id, other];
      const updated = await api('POST', '/api/item-rules/copy', { from, to, mode });
      if (direction === 'in') {
        adopt(state, updated);
        refresh(state);
      }
      panel.hidden = true;
      toast(direction === 'in' ? `${updated.count} kural bu karaktere kopyalandı` : `Kurallar ${updated.characterName} karakterine kopyalandı (${updated.count})`);
    } catch (err) {
      toast(err.message, true);
    }
  }

  document.addEventListener('click', (e) => {
    const win = e.target.closest?.('.ko-window[data-manager]');
    if (!win) return;
    const action = e.target.closest('[data-rule-action]');
    if (action && !action.disabled) {
      const name = action.dataset.ruleAction;
      if (name === 'save') return save(win, false);
      if (name === 'remove') return save(win, true);
      if (name === 'copy-panel') return openCopy(win);
      if (name === 'copy') return copy(win);
      return;
    }
    const slot = e.target.closest('.ko-slot[data-item-id]');
    if (slot && !slot.classList.contains('ghost')) openEditor(win, slot);
  });

  KO.itemRules = { load, dotsHtml, lines, toolbarHtml, ruleCode };
})();
