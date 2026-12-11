'use strict';

// Item / Skill ikonları ve tooltipleri (saf div/CSS/PNG).
// Sayfaya KO.icons.item(id, {...}) / KO.icons.skill(id) çıktısını (<span class="ko-icon" ...>) yazmak yeterlidir:
// eleman DOM'a girince model /api/tooltip/* üzerinden toplu alınır, ikon PNG'si yerleştirilir, üzerine gelince tooltip çizilir.
// Model sunucuda Data.db'den kurulur: metin + renk satırları ve PNG yolu.
(() => {
  const { api, escapeHtml } = KO;
  const BATCH = 200;

  const models = new Map(); // anahtar -> model
  const waiting = new Map(); // anahtar -> { kind, context, request, elements }
  let flushTimer = null;
  let tip = null;
  let hovered = null;
  let currentProfile = '';

  const el = (tag, cls, text) => {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  };
  const int = (value) => (value === undefined || value === '' ? undefined : Number(value));

  function describe(node) {
    if (node.dataset.skillId) {
      const id = Number(node.dataset.skillId);
      return { kind: 'skill', profile: currentProfile, key: `${currentProfile ? `${currentProfile}:` : ''}s:${id}`, request: id };
    }
    const id = Number(node.dataset.itemId);
    const context = node.dataset.context || 'inventory';
    const count = int(node.dataset.count);
    const durabilityPercent = int(node.dataset.durability);
    const durability = int(node.dataset.dur);
    const flag = int(node.dataset.flag);
    const expiration = int(node.dataset.expiration);
    // Takılı set: ekipman penceresinin 14 yuvasındaki eşya ID'leri ve bu ikonun yuvası
    const equipment = node.dataset.set || undefined;
    const slot = equipment ? int(node.dataset.slot) : undefined;
    return {
      kind: 'item',
      context,
      profile: currentProfile,
      key: `${currentProfile ? `${currentProfile}:` : ''}i:${id}:${context}:${count ?? ''}:${durabilityPercent ?? ''}:${durability ?? ''}:${flag ?? ''}:${expiration ?? ''}:${slot ?? ''}:${equipment ?? ''}`,
      request: { id, count, durabilityPercent, durability, flag, expiration, equipment, slot },
    };
  }

  // İkon: PNG + köşe yazıları (seviye, adet)
  function apply(node, model) {
    // Karşı el gölgesi: silah çift el değilse gölge kaldırılır, yuva boş görünür
    if (node.dataset.twoHandOnly && !(model.ok && model.twoHanded)) {
      node.closest('.ko-slot')?.classList.replace('ghost', 'vacant');
      node.remove();
      return;
    }
    node.dataset.state = model.ok ? 'ready' : 'error';
    node.classList.toggle('noicon', !model.icon); // PNG'si olmayan eşya: '?' ama tooltip çalışır
    node.classList.toggle('broken', !!model.broken); // dayanıklılık 0: yanık (kırmızı yarı saydam)
    node.replaceChildren();
    if (model.ok && model.icon) node.append(Object.assign(el('img'), { src: model.icon, alt: '', draggable: false }));
    if (model.grade) {
      const g = el('span', 'ko-grade', model.grade);
      g.style.color = model.gradeColor;
      node.append(g);
    }
    if (model.count) node.append(el('span', 'ko-count', String(model.count)));
    if (!model.ok) node.title = model.error || 'Bilinmiyor';
  }

  function queue(node) {
    if (!Number.isFinite(Number(node.dataset.skillId ?? node.dataset.itemId))) return;
    const job = describe(node);
    node.dataset.key = job.key;
    node.dataset.state = 'loading';
    if (models.has(job.key)) return apply(node, models.get(job.key));
    if (!waiting.has(job.key)) waiting.set(job.key, { ...job, elements: new Set() });
    waiting.get(job.key).elements.add(node);
    if (!flushTimer) flushTimer = setTimeout(flush, 0);
  }

  async function request(jobs, call) {
    let results;
    try {
      results = await call();
    } catch (err) {
      results = jobs.map(() => ({ ok: false, failed: true, error: err.message }));
    }
    jobs.forEach((job, i) => {
      const model = results[i] || { ok: false, error: 'Yanıt yok' };
      if (!model.failed) models.set(job.key, model);
      for (const node of job.elements) if (node.dataset.key === job.key) apply(node, model);
    });
  }

  function flush() {
    flushTimer = null;
    const groups = new Map(); // "skill" | "item:<context>" -> işler
    for (const job of waiting.values()) {
      const group = `${job.profile || ''}:${job.kind === 'skill' ? 'skill' : `item:${job.context}`}`;
      if (!groups.has(group)) groups.set(group, []);
      groups.get(group).push(job);
    }
    waiting.clear();
    for (const [group, list] of groups) {
      for (let i = 0; i < list.length; i += BATCH) {
        const part = list.slice(i, i + BATCH);
        const profile = part[0].profile || undefined;
        if (part[0].kind === 'skill') request(part, () => api('POST', '/api/tooltip/skills', { ids: part.map((j) => j.request), profile }));
        else request(part, () => api('POST', '/api/tooltip/items', { context: part[0].context, items: part.map((j) => j.request), profile }));
      }
    }
  }

  function hydrate(root = document) {
    if (root.matches?.('.ko-icon:not([data-state])')) queue(root);
    for (const node of root.querySelectorAll('.ko-icon:not([data-state])')) queue(node);
  }

  // Metindeki istemci renk etiketleri <font color=@#RRGGBB@>...</font> -> renkli span
  function colored(cls, text, color) {
    const box = el('div', cls);
    if (color) box.style.color = color;
    const re = /<font color=@(#[0-9a-fA-F]{6})@>([\s\S]*?)<\/font>/g;
    let last = 0;
    for (let m; (m = re.exec(text)); last = re.lastIndex) {
      if (m.index > last) box.append(text.slice(last, m.index));
      const span = el('span', null, m[2]);
      span.style.color = m[1];
      box.append(span);
    }
    if (last < text.length) box.append(text.slice(last));
    return box;
  }

  // Eşya adındaki <selfname>: eşyanın sahibinin adı (ikonun ya da penceresinin data-owner değeri)
  const ownerName = () => hovered?.closest('[data-owner]')?.dataset.owner || '';
  const withOwner = (text) => {
    const owner = ownerName();
    return owner && text ? String(text).replace(/<selfname>/gi, owner) : text;
  };

  function paintItem(m) {
    tip.className = `ko-tooltip${m.wide ? ' wide' : ''}`;
    if (m.title) tip.append(el('div', 'kt-title', m.title));
    const head = el('div', 'kt-head');
    const icon = el('span', 'kt-icon');
    if (m.icon) icon.append(Object.assign(el('img'), { src: m.icon, alt: '' }));
    const name = el('div', 'kt-name', withOwner(m.name));
    name.style.color = m.color;
    head.append(icon, name);
    tip.append(head);
    if (m.rarity) {
      const rarity = el('div', 'kt-right', m.rarity);
      rarity.style.color = m.color;
      tip.append(rarity);
    }
    if (m.type) tip.append(el('div', 'kt-right', m.type));
    if (m.durability) {
      const row = el('div', `kt-durability${m.durability.low ? ' low' : ''}`, m.durability.text);
      const bar = el('span', 'kt-bar');
      const fill = el('i');
      fill.style.width = `${m.durability.percent}%`;
      bar.append(fill);
      row.append(bar);
      tip.append(row);
    }
    for (const g of m.groups) {
      const box = el('div', `kt-group${g.align === 'center' ? ' center' : ''}`);
      for (const l of g.lines) box.append(colored('kt-line', withOwner(l.text), l.color));
      tip.append(box);
    }
    if (m.remark) tip.append(colored('kt-remark', `*${m.remark}*`));
    // Karakterin eşya kuralı (eşya penceresindeki yuvadan)
    const ruleLines = KO.itemRules ? KO.itemRules.lines(hovered?.closest('.ko-slot')?.dataset.rule) : [];
    if (ruleLines.length) {
      const box = el('div', 'kt-group kt-rules');
      for (const text of ruleLines) box.append(el('div', 'kt-line', text));
      tip.append(box);
    }
    if (m.prices?.length) {
      const box = el('div', 'kt-group kt-prices');
      for (const l of m.prices) box.append(colored('kt-line', l.text, l.color));
      tip.append(box);
    }
  }

  function paintSkill(m) {
    tip.className = 'ko-tooltip skill';
    tip.append(el('div', 'kt-title', 'Skill'));
    const head = el('div', 'kt-head');
    const icon = el('span', 'kt-icon');
    if (m.icon) icon.append(Object.assign(el('img'), { src: m.icon, alt: '' }));
    head.append(icon, el('div', 'kt-name skill', m.name));
    tip.append(head);
    const box = el('div', 'kt-group');
    for (const text of m.lines) box.append(colored('kt-line', text));
    tip.append(box);
  }

  function position(anchor) {
    const rect = anchor.getBoundingClientRect();
    const margin = 8;
    let left = rect.right + margin;
    if (left + tip.offsetWidth > window.innerWidth - margin) left = Math.max(margin, rect.left - tip.offsetWidth - margin);
    tip.style.left = `${left}px`;
    tip.style.top = `${Math.max(margin, Math.min(rect.top, window.innerHeight - tip.offsetHeight - margin))}px`;
  }

  function show(node) {
    const model = models.get(node.dataset.key);
    if (!model?.ok) return;
    hovered = node;
    tip.replaceChildren();
    if (node.dataset.skillId) paintSkill(model);
    else paintItem(model);
    tip.hidden = false;
    position(node);
  }

  function hide() {
    hovered = null;
    if (tip) tip.hidden = true;
  }

  function attrs(values) {
    return Object.entries(values)
      .filter(([, v]) => v !== undefined && v !== null && v !== '')
      .map(([k, v]) => ` data-${k}="${escapeHtml(v)}"`)
      .join('');
  }
  const sizeClass = (size) => (size === 'sm' || size === 'xs' ? ` ${size}` : '');

  // opts: {context: 'equipment'|'inventory'|'warehouse', count, durability (yüzde), dur (ham dayanıklılık), flag, expiration,
  //        owner: <selfname> yerine yazılacak sahip adı, size: 'sm' (32px) | 'xs' (24px), setSlots: 14 ekipman yuvasının eşya ID'leri (takılı set bonusu için), slot: bu ikonun yuvası}
  function item(id, opts = {}) {
    if (!id) return '';
    return `<span class="ko-icon${sizeClass(opts.size)}"${attrs({
      'item-id': id, context: opts.context, count: opts.count, durability: opts.durability, dur: opts.dur, flag: opts.flag || undefined,
      expiration: opts.expiration || undefined, 'two-hand-only': opts.twoHandOnly ? 1 : undefined,
      set: opts.setSlots ? opts.setSlots.map((x) => Number(x) || 0).join(',') : undefined, slot: opts.setSlots ? opts.slot : undefined,
      owner: opts.owner,
    })}></span>`;
  }

  // Manager'dan gelen eşya kaydı -> ikon seçenekleri
  const fromItem = (item, context, extra = {}) => ({
    context, count: item.count > 1 ? item.count : undefined, durability: item.durability, dur: item.dur, flag: item.flag, expiration: item.expiration, ...extra,
  });

  function skill(id, opts = {}) {
    if (!id) return '';
    return `<span class="ko-icon${sizeClass(opts.size)}"${attrs({ 'skill-id': id })}></span>`;
  }

  // Sayfa (ör. canlı tablo) yeniden çizildiğinde fare hâlâ bir ikonun üzerindeyse tooltip yeni elemana geçer
  let mouse = null;
  document.addEventListener('mousemove', (e) => { mouse = { x: e.clientX, y: e.clientY }; }, { passive: true });
  function rehover() {
    const node = mouse && document.elementFromPoint(mouse.x, mouse.y)?.closest?.('.ko-icon[data-state="ready"]');
    if (node) show(node);
    else hide();
  }

  document.addEventListener('mouseover', (e) => {
    const node = e.target.closest?.('.ko-icon[data-state="ready"]');
    if (node && node !== hovered) show(node);
  });
  document.addEventListener('mouseout', (e) => {
    if (hovered && !hovered.contains(e.relatedTarget)) hide();
  });
  window.addEventListener('scroll', hide, true);
  window.addEventListener('blur', hide);

  tip = el('div', 'ko-tooltip');
  tip.setAttribute('role', 'tooltip');
  tip.hidden = true;
  document.body.append(tip);
  hydrate();
  new MutationObserver((records) => {
    for (const r of records) for (const node of r.addedNodes) if (node.nodeType === 1) hydrate(node);
    if (hovered && !hovered.isConnected) rehover();
  }).observe(document.body, { childList: true, subtree: true });

  function setProfile(profile) {
    const next = String(profile || '');
    if (next === currentProfile) return;
    currentProfile = next;
    for (const node of document.querySelectorAll('.ko-icon[data-state]')) {
      delete node.dataset.state;
      queue(node);
    }
  }

  KO.icons = { item, skill, hydrate, fromItem, setProfile };
})();
