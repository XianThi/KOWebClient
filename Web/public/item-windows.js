'use strict';

// Oyun içi eşya pencereleri (saf div/CSS ızgara). Yuvalar Manager'ın gönderdiği "index" ile yerleşir.
//   ekipman 3x5 · envanter 7x4 + Noah · kostüm 3x4 (son satır magic bag yuvaları) · magic bag 3 sekme x 3x4
//   banka 8 sayfa x 6x4 + Noah · VIP depo 4 sayfa x 6x8
// Sekme/sayfa geçişi DOM içinde yapılır (sunucuya gitmez).
(() => {
  const { escapeHtml, formatNumber } = KO;

  // Kostüm ızgarası: istemci kostüm yuva numaraları (MYINFO'da 6 yok); son satır magic bag yuvaları
  const COSTUME_LAYOUT = [0, 1, 5, 2, 4, 3, 7, 8, 9];
  const RIGHT_HAND = 6;
  const LEFT_HAND = 8;

  let slotNames = null;
  async function equipmentSlotNames() {
    if (!slotNames) {
      try {
        slotNames = (await KO.api('GET', '/api/gamedata')).equipmentSlots || {};
      } catch {
        slotNames = {};
      }
    }
    return slotNames;
  }

  // Yuva numarası (index) ile; index göndermeyen eski Manager sürümlerinde ekipman yuva adından, diğerleri sırayla yerleşir
  function byIndex(items, names) {
    const map = new Map();
    const byName = names ? new Map(Object.entries(names).map(([i, n]) => [n, Number(i)])) : null;
    (items || []).forEach((item, order) => {
      const index = item.index >= 0 ? item.index : byName?.get(item.slot) ?? (byName ? -1 : order);
      if (index >= 0 && !map.has(index)) map.set(index, item);
    });
    return map;
  }

  // Çizilen pencerenin karakter kuralları (render senkron bölümünde ayarlanır)
  let rules = null;

  // extra: ikon seçeneklerine eklenir (ekipmanda takılı set için setSlots + slot)
  function cell(item, context, label = '', extra = {}) {
    if (!item) return `<div class="ko-slot vacant" data-label="${escapeHtml(label)}"></div>`;
    const icon = KO.icons.item(item.id, KO.icons.fromItem(item, context, extra));
    if (!rules) return `<div class="ko-slot">${icon}</div>`;
    const rule = rules.rules.get(Number(item.id));
    return `<div class="ko-slot" data-item-id="${item.id}" data-item-name="${escapeHtml(item.name || '')}" data-rule="${KO.itemRules.ruleCode(rule)}">${icon}${KO.itemRules.dotsHtml(rule)}</div>`;
  }

  const grid = (cols, cells) => `<div class="ko-slots" style="--cols:${cols}">${cells.join('')}</div>`;
  const noah = (amount) => `<div class="ko-noah"><span>Noah</span><b>${formatNumber(amount || 0)}</b></div>`;
  const note = (text) => (text ? `<div class="ko-window-note">${escapeHtml(text)}</div>` : '');

  // Sekmeli sayfalar (magic bag, VIP): üstte sekmeler
  function tabbed(labels, bodies, disabled = []) {
    const first = labels.findIndex((_, i) => !disabled[i]);
    return `<div class="ko-tabs">${labels.map((l, i) => `<button type="button" data-ko-page="${i}"${i === first ? ' class="active"' : ''}${disabled[i] ? ' disabled' : ''}>${escapeHtml(l)}</button>`).join('')}</div>
      ${bodies.map((b, i) => `<div class="ko-page"${i === first ? '' : ' hidden'}>${b}</div>`).join('')}`;
  }

  // Sayfa çevirmeli (banka): altta ◀ n ▶ ve Noah
  function paged(bodies, footer) {
    return `${bodies.map((b, i) => `<div class="ko-page"${i ? ' hidden' : ''}>${b}</div>`).join('')}
      <div class="ko-pager"><button type="button" data-ko-step="-1" aria-label="Önceki sayfa">◀</button><span class="ko-page-no">1</span>
      <button type="button" data-ko-step="1" aria-label="Sonraki sayfa">▶</button><span class="ko-pager-fill"></span>${footer}</div>`;
  }

  const frame = (kind, body) => (rules
    ? `<div class="ko-window" data-window="${kind}" data-manager="${escapeHtml(rules.manager)}" data-player="${escapeHtml(rules.player)}">${KO.itemRules.toolbarHtml(rules)}${body}</div>`
    : `<div class="ko-window" data-window="${kind}">${body}</div>`);

  // ctx.rules: KO.itemRules.load() sonucu (yoksa kuralsız çizilir)
  async function render(kind, info, ctx = {}) {
    const names = kind === 'equipment' ? await equipmentSlotNames() : null;
    rules = ctx.rules || null;
    switch (kind) {
      case 'equipment': {
        const items = byIndex(info.equipment, names);
        // Takılı set bonusu için 14 yuvanın eşya ID'leri her ikona verilir (sunucu set maskesini bundan kurar)
        const setSlots = Array.from({ length: 14 }, (_, i) => items.get(i)?.id || 0);
        const cells = Array.from({ length: 14 }, (_, i) => cell(items.get(i), 'equipment', names[i] || '', { setSlots, slot: i }));
        // Çift el silah karşı eli kapatır: boş olan karşı elde aynı ikon soluk gösterilir (silah çift el değilse ikon kaldırılır)
        for (const [hand, other] of [[RIGHT_HAND, LEFT_HAND], [LEFT_HAND, RIGHT_HAND]]) {
          const weapon = items.get(hand);
          if (weapon && !items.get(other)) {
            cells[other] = `<div class="ko-slot ghost" data-label="${escapeHtml(names[other] || '')}">${KO.icons.item(weapon.id, { context: 'equipment', durability: weapon.durability, twoHandOnly: true })}</div>`;
          }
        }
        return frame(kind, grid(3, [...cells, '<div class="ko-slot disabled"></div>']));
      }
      case 'inventory': {
        const items = byIndex(info.inventory);
        return frame(kind, grid(7, Array.from({ length: 28 }, (_, i) => cell(items.get(i), 'inventory'))) + noah(info.gold));
      }
      case 'costume': {
        const costume = byIndex(info.costume);
        const bags = byIndex(info.magicBags);
        const cells = [...COSTUME_LAYOUT.map((i) => cell(costume.get(i), 'equipment')), ...[0, 1, 2].map((i) => cell(bags.get(i), 'equipment', `Bag ${i + 1}`))];
        return frame(kind, grid(3, cells));
      }
      case 'magicbag': {
        const bags = byIndex(info.magicBags);
        const items = byIndex(info.magicBagItems);
        const bodies = [0, 1, 2].map((b) => grid(3, Array.from({ length: 12 }, (_, i) => cell(items.get(b * 12 + i), 'inventory'))));
        const disabled = [0, 1, 2].map((b) => !bags.has(b));
        return frame(kind, (disabled.every(Boolean) ? note('Takılı magic bag yok.') : '') + tabbed(['Bag 1', 'Bag 2', 'Bag 3'], bodies, disabled));
      }
      case 'bank': {
        const items = byIndex(info.bank);
        const bodies = Array.from({ length: 8 }, (_, p) => grid(6, Array.from({ length: 24 }, (_, i) => cell(items.get(p * 24 + i), 'warehouse'))));
        return frame(kind, note(info.bankKnown ? '' : 'Banka henüz açılmadı; içerik bilinmiyor.') + paged(bodies, noah(info.bankKnown ? info.bankGold : 0)));
      }
      case 'vip': {
        // Tek pencere 6x8 (sayfalama yok). Anahtar yoksa (depo kilitli) yuvalar anahtar deliğiyle kapalı görünür.
        const items = byIndex(info.vipStorage);
        const unlocked = !!info.vipStoragePages?.[0]?.unlocked;
        const locked = info.vipStorageKnown && !unlocked;
        const cells = Array.from({ length: 48 }, (_, i) => (locked ? '<div class="ko-slot locked"></div>' : cell(items.get(i), 'warehouse')));
        const header = !info.vipStorageKnown
          ? 'VIP depo henüz açılmadı; içerik bilinmiyor.'
          : `${locked ? 'Kilitli: VIP anahtarı yok' : 'Açık'}${unlocked && info.vipStoragePages[0].expiration ? ` · bitiş ${KO.formatDate(info.vipStoragePages[0].expiration * 1000)}` : ''} · son açılış ${KO.formatDate(info.vipStorageCapturedAt)}`;
        return frame(kind, note(header) + grid(6, cells));
      }
      default:
        return '';
    }
  }

  function showPage(win, index) {
    const pages = [...win.querySelectorAll(':scope > .ko-page')];
    if (index < 0 || index >= pages.length) return;
    pages.forEach((p, i) => { p.hidden = i !== index; });
    win.querySelectorAll('[data-ko-page]').forEach((b) => b.classList.toggle('active', Number(b.dataset.koPage) === index));
    const no = win.querySelector('.ko-page-no');
    if (no) no.textContent = String(index + 1);
  }

  document.addEventListener('click', (e) => {
    const button = e.target.closest?.('.ko-window [data-ko-page], .ko-window [data-ko-step]');
    if (!button || button.disabled) return;
    const win = button.closest('.ko-window');
    if (button.dataset.koPage !== undefined) return showPage(win, Number(button.dataset.koPage));
    const pages = [...win.querySelectorAll(':scope > .ko-page')];
    showPage(win, pages.findIndex((p) => !p.hidden) + Number(button.dataset.koStep));
  });

  KO.itemWindows = { render };
})();
