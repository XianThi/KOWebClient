'use strict';

// Harita görünümü: bölgenin düşük çözünürlüklü bake görüntüsü (<img>) üzerinde div işaretler, isim etiketleri ve efektler.
// Görüntünün sol kenarı minX, üst kenarı maxZ. Fare (eski web haritası gibi):
//   sağ tuş basılı sürükle: kaydır · tekerlek: yakınlaştır · sol tık: aktörü hedef al / gate'e git / noktayı seç
//   sol çift tık: oraya yürü · Ctrl + sol sürükle: farm alanı çiz (onArea)

(() => {
  // Oyuncudan bakınca (yaratık olmayan) NPC'nin düşmanlığı; eski ebApp NativeHostility (istemci 79F7ED..7A008A),
  // mod: WIZ_ZONEABILITY 1. NPC'nin klanı / ittifakı yoktur. Bilinmeyen modda (paket gelmedi / 9) dost sayılır.
  //   0,2,3,4,6,7,8,10: yalnız ulusu 0 olan NPC düşman (Moradon vb.: El Morad / Karus NPC'leri dost)
  //   1: ulus farkı düşman, ulus 3 hariç · 5 ve 10'dan büyük: hepsi düşman
  function npcHostile(mode, selfNation, npcNation) {
    if (mode === undefined || mode === null || mode < 0 || mode === 9) return false;
    if (mode === 1) return !!selfNation && npcNation !== selfNation && npcNation !== 3 && selfNation !== 3;
    if (mode === 5 || mode > 10) return true;
    return npcNation === 0;
  }

  const MAX_ZOOM = 64; // en yakın: bölge görünüme sığdırılmış halinin 64 katı
  const FOCUS_ZOOM = 6; // "Karakter": en az bu yakınlıkta karakter ortaya alınır
  const LABEL_SCALE = 1.2;     // px/m: bunun altında isimler gizlenir (kalabalıkta okunmaz)
  const EFFECT_MS = 1900;
  const MAX_EFFECTS = 32;
  const ROUTE_ERRORS = {
    NAV_NO_START_NODE: 'Karakter yürünebilir alanda değil',
    NAV_NO_END_NODE: 'Seçilen nokta yürünebilir değil',
    NAV_NO_PATH: 'Seçilen noktaya yol yok',
    NAV_POLICY: 'Seçilen nokta kapalı alanda',
  };
  // Eski web nameplate renkleri (istemcinin renk kuralları)
  const COLORS = { self: '#64d2ff', friend: '#8080ff', enemy: '#ff6060', party: '#ffff00', npc: '#c0c0ff', enemyNpc: '#ff8080', gate: '#e8c76a', dead: '#878787', clan: '#ff4040', bundle: '#f1ce63' };
  function monsterColor(viewer, level) {
    if (!viewer || !level) return '#eaeaea';
    const delta = viewer - level;
    if (delta > 5) return '#1ddb16';
    if (delta >= -5) return '#eaeaea';
    if (delta >= -10) return '#ff9436';
    return '#ff0000';
  }
  const fmt = (v) => Number(v).toLocaleString('tr-TR');
  const esc = (v) => KO.escapeHtml(String(v ?? ''));

  class MapView {
    // options: onPick(x, z), onGo(x, z), onTarget(id), onGate(id), onArea([x1, z1, x2, z2]),
    //   onContext({ kind: 'npc' | 'gate' | 'user' | 'monster', id }) — sürüklemeden sağ tık
    //   onFarm() — farm merkezi düğmesine sol tık (burada farm yap), onFarmMove(area) — merkez sürüklenerek alan taşındı,
    //   farmMenu() -> [{label, run}] — farm merkezine sağ tık menüsü (eski web farm-area.js)
    constructor(root, options = {}) {
      this.root = root;
      this.opt = options;
      this.map = null;      // /api/map/:key yanıtı
      this.key = 0;
      this.loading = 0;
      this.zoom = 1;
      this.center = null;   // [x, z]
      this.follow = true;
      this.world = null;
      this.ctx = {};        // level, nation, partyIds, gates, area, titleName
      this.picked = null;   // [x, z]
      this.labels = true;
      this.drawing = null;  // Ctrl + sürükle: {a: [x, z], b: [x, z]}
      this.farmDrag = null; // farm merkezi sürüklenirken alanın yeni hali {rect | center, radius}
      this.blockMode = false; // "Geçilmez alan çiz": sol fareyle sürükle -> opt.onBlock(rect)
      this.menu = null;
      this.sceneSeq = null; // görülen son olay
      this.effects = [];
      this.frame = 0;
      this.skillIcons = new Map(); // skill -> url | null
      this.items = new Map();      // eşya -> {name, icon} | null
      root.innerHTML = `
        <div class="cp-map-view">
          <img class="cp-map-img" alt="" draggable="false" hidden>
          <div class="cp-map-marks"></div>
          <div class="cp-map-fx"></div>
          <div class="cp-map-empty muted small"></div>
        </div>
        <div class="cp-map-bar">
          <span class="cp-map-coord muted small"></span>
          <span class="cp-map-msg text-warn small"></span>
          <span class="cp-map-fill"></span>
          <button type="button" class="cp-btn" data-map="block" title="Rotaların geçmeyeceği alan çiz (haritaya göre kaydedilir)">Geçilmez alan çiz</button>
          <button type="button" class="cp-btn" data-map="block-undo" hidden>Son alanı kaldır</button>
          <button type="button" class="cp-btn" data-map="block-clear" hidden>Alanları temizle</button>
          <button type="button" class="cp-btn" data-map="labels">İsimler</button>
          <button type="button" class="cp-btn" data-map="out">−</button>
          <button type="button" class="cp-btn" data-map="in">+</button>
          <button type="button" class="cp-btn" data-map="focus" title="Karakteri ortala ve takip et">◎ Karakter</button>
          <button type="button" class="cp-btn" data-map="big">Büyüt</button>
        </div>`;
      this.view = root.querySelector('.cp-map-view');
      this.img = root.querySelector('.cp-map-img');
      this.marks = root.querySelector('.cp-map-marks');
      this.fx = root.querySelector('.cp-map-fx');
      this.empty = root.querySelector('.cp-map-empty');
      this.coord = root.querySelector('.cp-map-coord');
      this.msg = root.querySelector('.cp-map-msg');
      try { this.labels = localStorage.getItem('ko-map-labels') !== '0'; } catch { /* depolama yok */ }
      root.querySelector('[data-map="labels"]').classList.toggle('active', this.labels);
      this.img.addEventListener('load', () => { this.img.hidden = false; this.layout(); });
      this.bind();
      this.setEmpty('Harita bekleniyor…');
      new ResizeObserver(() => this.layout()).observe(this.view);
    }

    setEmpty(text) {
      this.empty.textContent = text;
      this.empty.hidden = !text;
    }

    // ------------------------------------------------------------ Veri

    // summary: status özeti (navigation.bake, movement), world: player.world ayrıntısı, ctx: çizim bağlamı
    async update(summary, world, ctx = {}) {
      this.world = world;
      this.ctx = ctx;
      const error = summary?.movement?.lastError || '';
      this.msg.textContent = this.blockMode ? 'Sol fareyle sürükleyin; Esc çizimi bitirir.' : error ? ROUTE_ERRORS[error] || error : '';
      this.takeScene(world?.scene);
      const key = summary?.navigation?.bake || 0;
      const profile = summary?.navigation?.profile || '';
      this.profile = profile;
      const mapId = profile ? `${profile}:${key}` : String(key);
      if (mapId !== this.mapId) {
        this.key = key;
        this.mapId = mapId;
        this.map = null;
        this.img.hidden = true;
        this.img.removeAttribute('src');
        this.picked = null;
        this.zoom = 1;
        this.follow = true;
        if (!key) this.setEmpty('Bölge bilinmiyor');
        else {
          this.setEmpty('Harita yükleniyor…');
          const ticket = ++this.loading;
          try {
            const url = profile ? `/api/map/${key}?profile=${encodeURIComponent(profile)}` : `/api/map/${key}`;
            const map = await KO.api('GET', url);
            if (ticket !== this.loading) return;
            this.map = map;
            this.setEmpty('');
            this.img.src = map.image;
            this.opt.onMapLoad?.(map);
          } catch (err) {
            if (ticket === this.loading) this.setEmpty(err.message || 'Harita alınamadı');
          }
        }
      }
      this.layout();
    }

    // ------------------------------------------------------------ Dönüşümler

    size() {
      return { w: this.view.clientWidth || 1, h: this.view.clientHeight || 1 };
    }

    scale() {
      const b = this.map.bounds, { w, h } = this.size();
      return Math.min(w / (b.maxX - b.minX), h / (b.maxZ - b.minZ)) * this.zoom;
    }

    clampCenter() {
      const b = this.map.bounds;
      if (!this.center) this.center = [(b.minX + b.maxX) / 2, (b.minZ + b.maxZ) / 2];
      // Görünüm harita dışına taşmaz; harita görünümden küçükse ortalanır
      const s = this.scale(), { w, h } = this.size();
      const fit = (v, min, max, half) => (max - min <= half * 2 ? (min + max) / 2 : Math.max(min + half, Math.min(max - half, v)));
      this.center[0] = fit(this.center[0], b.minX, b.maxX, w / 2 / s);
      this.center[1] = fit(this.center[1], b.minZ, b.maxZ, h / 2 / s);
    }

    toScreen(x, z) {
      const s = this.scale(), { w, h } = this.size();
      return [w / 2 + (x - this.center[0]) * s, h / 2 - (z - this.center[1]) * s];
    }

    toWorld(px, py) {
      const s = this.scale(), { w, h } = this.size();
      return [this.center[0] + (px - w / 2) / s, this.center[1] - (py - h / 2) / s];
    }

    // ------------------------------------------------------------ Çizim

    layout() {
      if (!this.map) {
        this.marks.innerHTML = '';
        return;
      }
      const self = this.world?.position;
      if (this.follow && self) this.center = [self[0], self[2]];
      this.syncFocus();
      this.clampCenter();
      const b = this.map.bounds, s = this.scale();
      const [left, top] = this.toScreen(b.minX, b.maxZ);
      Object.assign(this.img.style, { left: `${left}px`, top: `${top}px`, width: `${(b.maxX - b.minX) * s}px`, height: `${(b.maxZ - b.minZ) * s}px` });
      this.drawMarks();
      this.drawEffects();
    }

    // Aktörün etiketi: ad, renk, şekil (eski web nameplate: yaratık üçgen, NPC elmas, oyuncu daire, gate çerçeve)
    plate(kind, a) {
      const ctx = this.ctx, selfNation = ctx.nation || 0;
      if (kind === 'npc') {
        const shape = a.monster ? 'tri' : 'dia';
        let color;
        if (a.dead) color = COLORS.dead;
        else if (a.monster) color = monsterColor(ctx.level, a.level);
        else color = npcHostile(ctx.zoneAbility, selfNation, a.nation || 0) ? COLORS.enemyNpc : COLORS.npc;
        return { shape, color, name: a.monster && a.level ? `${a.name || a.ssid} [${a.level}]` : a.name || String(a.ssid) };
      }
      let color = a.nation && selfNation ? (a.nation === selfNation ? COLORS.friend : COLORS.enemy) : '#eaeaea';
      if (ctx.partyIds?.has(a.id)) color = COLORS.party;
      if (a.dead) color = COLORS.dead;
      const title = a.coverTitle > 0 ? ctx.titleName?.(a.coverTitle) : '';
      const name = `${title ? `[${title}]` : ''}${a.name}${a.level ? ` (${a.level})` : ''}`;
      return { shape: 'dot', color, name, clan: a.clan || '' };
    }

    drawMarks() {
      const w = this.world, ctx = this.ctx, { w: vw, h: vh } = this.size(), s = this.scale();
      const out = [];
      const showLabels = this.labels && s >= LABEL_SCALE;
      const visible = ([x, y]) => x >= -60 && y >= -30 && x <= vw + 60 && y <= vh + 30;
      const at = (x, z) => this.toScreen(x, z).map((v) => v.toFixed(1));
      // Animasyonlar her çizimde yeniden kurulan öğelerde kesintisiz sürsün: evre ortak saate bağlı (negatif gecikme)
      const phase = `animation-delay:-${Math.round(performance.now() % 2400)}ms`;
      // state: {target, blink (doğuş koruması), stealth (görünmez), hideLabel}
      const mark = (x, z, cls, data, label, color, clan, state = {}) => {
        const p = this.toScreen(x, z);
        if (!visible(p)) return;
        const style = `left:${p[0].toFixed(1)}px;top:${p[1].toFixed(1)}px`;
        const fx = `${state.blink ? ' blink' : ''}${state.stealth ? ' stealth' : ''}`;
        if (state.target) out.push(`<i class="cp-ring" style="${style};${phase}"></i>`);
        out.push(`<i class="cp-mk ${cls}${fx}" style="${style};--c:${color || '#fff'};${phase}" ${data}></i>`);
        if (showLabels && label && !state.hideLabel) {
          // İsim ve clan satırı da şekil gibi tıklanır (hedef / gate / sağ tık menüsü)
          const hit = /data-(target|gate)=/.test(data);
          out.push(`<span class="cp-plate${fx}${hit ? ' hit' : ''}" style="${style};color:${color};${phase}" ${hit ? data : ''}>${clan ? `<em style="display:block;font-style:normal;color:${COLORS.clan}">${esc(clan)}</em>` : ''}${esc(label)}</span>`);
        }
      };
      // Farm alanı (asistan ayarı): dikdörtgen taralı, daire çerçeve
      for (const [x1, z1, x2, z2] of ctx.blocks || []) {
        const [l, t] = at(Math.min(x1, x2), Math.max(z1, z2)), [r, bt] = at(Math.max(x1, x2), Math.min(z1, z2));
        out.push(`<div class="cp-block" style="left:${l}px;top:${t}px;width:${(r - l).toFixed(1)}px;height:${(bt - t).toFixed(1)}px" title="Geçilmez alan"></div>`);
      }
      const area = this.farmDrag || ctx.area;
      if (area?.rect) {
        const [x1, z1, x2, z2] = area.rect;
        const [l, t] = at(Math.min(x1, x2), Math.max(z1, z2)), [r, bt] = at(Math.max(x1, x2), Math.min(z1, z2));
        out.push(`<div class="cp-area" style="left:${l}px;top:${t}px;width:${(r - l).toFixed(1)}px;height:${(bt - t).toFixed(1)}px"></div>`);
      } else if (area?.center && area.radius > 0) {
        const [cx, cy] = at(area.center[0], area.center[1]), d = (area.radius * 2 * s).toFixed(1);
        out.push(`<div class="cp-area round" style="left:${cx}px;top:${cy}px;width:${d}px;height:${d}px"></div>`);
      }
      // Farm alanı merkezi: sol tık burada farm yap, sürükle alanı taşı, sağ tık menü
      const farmCenter = area?.rect ? [(area.rect[0] + area.rect[2]) / 2, (area.rect[1] + area.rect[3]) / 2] : area?.center && area.radius > 0 ? area.center : null;
      if (farmCenter && !this.drawing) {
        const [fx, fy] = at(farmCenter[0], farmCenter[1]);
        out.push(`<button type="button" class="cp-farm-center${this.farmDrag ? ' moving' : ''}" data-farm style="left:${fx}px;top:${fy}px"
          title="Farm alanı merkezi (${farmCenter[0].toFixed(1)}, ${farmCenter[1].toFixed(1)}) — tıkla: burada farm yap · sürükle: alanı taşı · sağ tık: menü"><svg viewBox="0 0 40 40" aria-hidden="true"><circle cx="20" cy="20" r="13"/><path d="M20 1v10m0 18v10M1 20h10m18 0h10"/><path d="M16 13l13 7-13 7z"/></svg></button>`);
      }
      if (this.drawing) {
        const [a, b] = [this.drawing.a, this.drawing.b];
        const [l, t] = at(Math.min(a[0], b[0]), Math.max(a[1], b[1])), [r, bt] = at(Math.max(a[0], b[0]), Math.min(a[1], b[1]));
        out.push(`<div class="${this.drawing.block ? 'cp-block' : 'cp-area'} drawing" style="left:${l}px;top:${t}px;width:${(r - l).toFixed(1)}px;height:${(bt - t).toFixed(1)}px"></div>`);
      }
      // Gate'ler (Data.db NpcPosition, tür 5)
      // ctx.gate: {id, open, busy} — açık gate nabız gibi parlar, beklenen gate yanıp söner
      for (const g of (ctx.gates?.length ? ctx.gates : this.map?.gates) || []) {
        const st = ctx.gate?.id === g.id ? (ctx.gate.open ? ' open' : ctx.gate.busy ? ' pending' : '') : '';
        mark(g.x, g.z, `gate${st}`, `data-gate="${g.id}" title="${esc(g.name)} — tıkla / sağ tık: git ve aç"`, g.name, COLORS.gate);
      }
      if (w) {
        // Rota: konumdan kalan köşelere (geçilen kısım çizilmez)
        const route = w.route || [];
        if (route.length && w.position) {
          let prev = [w.position[0], w.position[2]];
          for (const p of route) {
            const [x1, y1] = this.toScreen(prev[0], prev[1]), [x2, y2] = this.toScreen(p[0], p[1]);
            const len = Math.hypot(x2 - x1, y2 - y1);
            if (len >= 0.5) out.push(`<b class="cp-mk-route" style="left:${x1.toFixed(1)}px;top:${y1.toFixed(1)}px;width:${len.toFixed(1)}px;transform:rotate(${Math.atan2(y2 - y1, x2 - x1).toFixed(4)}rad)"></b>`);
            prev = p;
          }
          mark(prev[0], prev[1], 'goal', 'title="Yürüyüş hedefi"');
        }
        const targetId = w.target?.id;
        for (const n of w.npcList || []) {
          const p = this.plate('npc', n);
          mark(n.position[0], n.position[2], `${p.shape}${n.dead ? ' dead' : ''}`,
            n.dead ? '' : `data-target="${n.id}" data-kind="${n.monster ? 'monster' : 'npc'}" title="${esc(n.name || n.ssid)}${n.level ? ` · Lv ${n.level}` : ''} — tıkla: hedef al${n.monster ? '' : ' · sağ tık: konuş'}"`, p.name, p.color, '',
            { target: n.id === targetId });
        }
        // Yerdeki loot kutuları (eski web "dropbox" şekli): [id, x, z, açıldı]
        for (const [id, x, z, opened] of w.lootBundles || []) {
          mark(x, z, `bundle${opened ? ' opened' : ''}`, `title="Loot kutusu #${id}${opened ? ' · açıldı' : ''}"`, '', COLORS.bundle);
        }
        for (const u of w.userList || []) {
          const p = this.plate('user', u);
          // Görünmez oyuncunun ismi yalnız parti üyesiyse görünür (istemcinin nameplate kuralı)
          const stealth = !!u.invisible && !u.dead;
          mark(u.position[0], u.position[2], `dot${u.dead ? ' dead' : ''}`,
            `data-target="${u.id}" data-kind="user" title="${esc(u.name)}${u.level ? ` · Lv ${u.level}` : ''}${stealth ? ' · görünmez' : ''} — tıkla: hedef al"`, p.name, p.color, p.clan,
            { target: u.id === targetId, blink: !!u.blinking, stealth, hideLabel: stealth && !ctx.partyIds?.has(u.id) });
        }
      }
      if (this.picked) mark(this.picked[0], this.picked[1], 'pick', `title="Seçilen nokta ${this.picked[0].toFixed(1)}, ${this.picked[1].toFixed(1)}"`);
      if (w?.position) {
        if (this.focusUntil > performance.now()) {
          const p = this.toScreen(w.position[0], w.position[2]);
          out.push(`<i class="cp-focus" style="left:${p[0].toFixed(1)}px;top:${p[1].toFixed(1)}px"></i>`);
        }
        mark(w.position[0], w.position[2], 'self', 'title="Karakter"', ctx.selfName, COLORS.self, '',
          { blink: !!w.blinking, stealth: !!w.invisible && !w.dead });
      }
      this.marks.innerHTML = out.join('');
    }

    // ------------------------------------------------------------ Efektler (skill, EXP, Noah, loyalty, eşya, seviye)

    takeScene(scene) {
      if (!scene) return;
      // İlk görüşte geçmiş olaylar oynatılmaz; Manager yeniden başladıysa sıra geriye düşer
      if (this.sceneSeq === null || scene.seq < this.sceneSeq) {
        this.sceneSeq = scene.seq;
        return;
      }
      if (document.hidden) {
        this.sceneSeq = scene.seq;
        return;
      }
      for (const [seq, kind, actor, id, amount] of scene.events || []) {
        if (seq <= this.sceneSeq) continue;
        this.sceneSeq = seq;
        this.addEffect(kind, actor, id, amount);
      }
      this.sceneSeq = Math.max(this.sceneSeq, scene.seq);
    }

    addEffect(kind, actor, id, amount) {
      const e = { kind, actor, id, amount, born: performance.now(), html: '' };
      if (kind === 'skill') {
        if (!id) return;
        e.html = this.skillHtml(id, e);
      } else if (kind === 'exp') e.html = `EXP +${fmt(amount)}`;
      else if (kind === 'coins') e.html = `Noah +${fmt(amount)}`;
      else if (kind === 'loyalty') e.html = `Loyalty +${fmt(amount)}`;
      else if (kind === 'level') e.html = `Seviye ${amount}!`;
      else if (kind === 'item') e.html = this.itemHtml(id, amount, e);
      else return;
      // Karakterin üstündeki yazılar üst üste binmesin
      e.slot = kind === 'skill' ? 0 : this.effects.filter((x) => x.kind !== 'skill' && performance.now() - x.born < 600).length;
      this.effects.push(e);
      while (this.effects.length > MAX_EFFECTS) this.effects.shift();
      this.animate();
    }

    // İkon; ikonu olmayan skill'de (dönüşüm vb.) adı yazılır
    skillHtml(id, e) {
      const render = (s) => (s.icon ? `<img src="${s.icon}" alt="" title="${esc(s.name)}">` : s.name ? `<span class="name">${esc(s.name)}</span>` : '');
      const cacheKey = `${this.profile || ''}:${id}`;
      const info = this.skillIcons.get(cacheKey);
      if (info === undefined) {
        this.skillIcons.set(cacheKey, null);
        KO.api('POST', '/api/tooltip/skills', { ids: [id], profile: this.profile || undefined }).then(([s]) => {
          const value = { icon: s?.icon || null, name: s?.name || '' };
          this.skillIcons.set(cacheKey, value);
          e.html = render(value);
        }).catch(() => {});
        return '';
      }
      return info ? render(info) : '';
    }

    itemHtml(id, count, e) {
      // Ad, tooltipteki ad rengiyle (nadirlik / artı) yazılır
      const render = (info) => `${info.icon ? `<img src="${info.icon}" alt="">` : ''}<span class="cp-fx-name"${info.color ? ` style="color:${info.color}"` : ''}>${esc(info.name || `#${id}`)}</span>${count > 1 ? ` x${fmt(count)}` : ''}`;
      const cacheKey = `${this.profile || ''}:${id}`;
      const info = this.items.get(cacheKey);
      if (info === undefined) {
        this.items.set(cacheKey, null);
        KO.api('POST', '/api/tooltip/items', { items: [{ id }], profile: this.profile || undefined }).then(([m]) => {
          const value = { name: m?.name || m?.title || '', icon: m?.icon || null, color: /^#[0-9a-f]{3,8}$/i.test(m?.color || '') ? m.color : null };
          this.items.set(cacheKey, value);
          e.html = render(value);
        }).catch(() => {});
        return render({ name: `#${id}` });
      }
      return render(info || { name: `#${id}` });
    }

    actorPosition(id) {
      const w = this.world;
      if (!w) return null;
      if (id === w.selfId || id < 0) return w.position;
      const n = (w.npcList || []).find((x) => x.id === id) || (w.userList || []).find((x) => x.id === id);
      return n && !n.dead ? n.position : null;
    }

    drawEffects() {
      if (!this.map) {
        this.fx.innerHTML = '';
        return;
      }
      const now = performance.now(), { w: vw, h: vh } = this.size();
      this.effects = this.effects.filter((e) => now - e.born < EFFECT_MS);
      const out = [];
      for (const e of this.effects) {
        if (!e.html) continue;
        const pos = this.actorPosition(e.kind === "skill" ? e.actor : -1);
        if (!pos) continue;
        const [x, y] = this.toScreen(pos[0], pos[2]);
        if (x < -40 || y < -40 || x > vw + 40 || y > vh + 40) continue;
        const t = (now - e.born) / EFFECT_MS;
        const rise = 46 * (1 - Math.pow(1 - t, 1.2)) + (e.kind === 'skill' ? 14 : 22 + e.slot * 16);
        const opacity = Math.max(0, 1 - Math.max(0, t - 0.15) / 0.85);
        out.push(`<div class="cp-fx ${e.kind}" style="left:${x.toFixed(1)}px;top:${(y - rise).toFixed(1)}px;opacity:${opacity.toFixed(2)}">${e.html}</div>`);
      }
      this.fx.innerHTML = out.join('');
    }

    animate() {
      if (this.frame) return;
      const step = () => {
        this.frame = 0;
        this.drawEffects();
        if (this.effects.length) this.frame = requestAnimationFrame(step);
      };
      this.frame = requestAnimationFrame(step);
    }

    // ------------------------------------------------------------ Etkileşim

    setZoom(zoom, anchor) {
      if (!this.map) return;
      const next = Math.max(1, Math.min(MAX_ZOOM, zoom));
      if (anchor && !this.follow) {
        // İmleç altındaki nokta yerinde kalır
        const before = this.toWorld(anchor[0], anchor[1]);
        this.zoom = next;
        const after = this.toWorld(anchor[0], anchor[1]);
        this.center = [this.center[0] + before[0] - after[0], this.center[1] + before[1] - after[1]];
      } else this.zoom = next;
      this.layout();
    }

    // "Geçilmez alan çiz" modu: sol fareyle sürüklenen dikdörtgen geçilmez alan olur
    setBlockMode(on) {
      this.blockMode = !!on;
      const b = this.root.querySelector('[data-map="block"]');
      b.classList.toggle('active', this.blockMode);
      b.textContent = this.blockMode ? 'Çizimi bitir' : 'Geçilmez alan çiz';
      this.root.querySelector('[data-map="block-undo"]').hidden = !this.blockMode;
      this.root.querySelector('[data-map="block-clear"]').hidden = !this.blockMode;
      this.view.classList.toggle('blocking', this.blockMode);
      this.msg.textContent = this.blockMode ? 'Sol fareyle sürükleyin; Esc çizimi bitirir.' : '';
    }

    // Karakteri ortala: yakınlık en az FOCUS_ZOOM, takip açılır, işaret kısa süre vurgulanır
    focusSelf() {
      if (!this.map) return;
      this.follow = true;
      this.zoom = Math.max(this.zoom, FOCUS_ZOOM);
      this.focusUntil = performance.now() + 1600;
      this.layout();
      this.syncFocus();
      setTimeout(() => this.drawMarks(), 1650);
    }

    syncFocus() {
      this.root.querySelector('[data-map="focus"]')?.classList.toggle('active', !!this.follow);
    }

    // Harita üzerinde açılan menü (eski web .farm-area-actions): items [{label, run}]
    showMenu(p, items) {
      this.hideMenu();
      if (!items?.length) return;
      const menu = document.createElement('div');
      menu.className = 'cp-map-menu';
      menu.setAttribute('role', 'menu');
      for (const item of items) {
        if (item.header) {
          const h = document.createElement('div');
          h.className = 'cp-map-menu-title';
          h.textContent = item.header;
          menu.append(h);
          continue;
        }
        const b = document.createElement('button');
        b.type = 'button';
        b.textContent = item.label;
        b.setAttribute('role', 'menuitem');
        if (item.title) b.title = item.title;
        b.disabled = !!item.disabled;
        b.addEventListener('click', (e) => { e.stopPropagation(); if (b.disabled) return; this.hideMenu(); item.run(); });
        menu.append(b);
      }
      menu.addEventListener('pointerdown', (e) => e.stopPropagation());
      this.view.append(menu);
      const { w, h } = this.size();
      menu.style.left = `${Math.max(4, Math.min(w - menu.offsetWidth - 4, p[0]))}px`;
      menu.style.top = `${Math.max(4, Math.min(h - menu.offsetHeight - 4, p[1]))}px`;
      this.menu = menu;
    }

    hideMenu() {
      this.menu?.remove();
      this.menu = null;
    }

    // Alanı dünya ekseninde kaydırır; harita sınırından taşmaz (eski translateArea)
    moveArea(area, dx, dz) {
      const b = this.map.bounds;
      if (area.rect) {
        const [x1, z1, x2, z2] = area.rect;
        dx = Math.max(b.minX - x1, Math.min(b.maxX - x2, dx));
        dz = Math.max(b.minZ - z1, Math.min(b.maxZ - z2, dz));
        return { ...area, rect: [x1 + dx, z1 + dz, x2 + dx, z2 + dz].map((v) => Math.round(v * 10) / 10) };
      }
      const c = [Math.max(b.minX, Math.min(b.maxX, area.center[0] + dx)), Math.max(b.minZ, Math.min(b.maxZ, area.center[1] + dz))];
      return { ...area, center: c.map((v) => Math.round(v * 10) / 10) };
    }

    pointer(e) {
      const r = this.view.getBoundingClientRect();
      return [e.clientX - r.left, e.clientY - r.top];
    }

    bind() {
      this.view.addEventListener('wheel', (e) => {
        if (!this.map) return;
        e.preventDefault();
        this.setZoom(this.zoom * (e.deltaY < 0 ? 1.25 : 0.8), this.pointer(e));
      }, { passive: false });
      // Sağ tık menüsü kapalı: sağ tuş kaydırma içindir
      this.view.addEventListener('contextmenu', (e) => e.preventDefault());

      let drag = null;
      this.view.addEventListener('pointerdown', (e) => {
        if (!this.map) return;
        const p = this.pointer(e);
        this.hideMenu();
        const farm = e.target.closest('[data-farm]');
        if (farm && (e.button === 0 || e.button === 2) && !e.ctrlKey) {
          drag = { mode: e.button === 0 ? 'farm' : 'farmMenu', start: p, world: this.toWorld(p[0], p[1]), area: this.ctx.area, moved: false };
          e.preventDefault();
          e.stopPropagation();
          this.view.setPointerCapture(e.pointerId);
          return;
        }
        if (e.button === 2) {
          drag = { mode: 'pan', start: p, center: [...this.center], moved: false, target: e.target.closest('[data-target],[data-gate]') };
        } else if (e.button === 0 && (e.ctrlKey || this.blockMode)) {
          const at = this.toWorld(p[0], p[1]);
          const block = this.blockMode && !e.ctrlKey;
          drag = { mode: 'area', block, start: p, moved: false };
          this.drawing = { a: at, b: at, block };
        } else if (e.button === 0) {
          drag = { mode: 'click', start: p, target: e.target.closest('[data-target],[data-gate]') };
        } else return;
        e.preventDefault();
        this.view.setPointerCapture(e.pointerId);
      });
      this.view.addEventListener('pointermove', (e) => {
        const p = this.pointer(e);
        if (this.map) {
          const [x, z] = this.toWorld(p[0], p[1]);
          this.coord.textContent = `${x.toFixed(1)}, ${z.toFixed(1)}`;
        }
        if (!drag || drag.mode === 'click') return;
        const dx = p[0] - drag.start[0], dy = p[1] - drag.start[1];
        if (!drag.moved && Math.hypot(dx, dy) < 4) return;
        drag.moved = true;
        if (drag.mode === 'farmMenu') return;
        if (drag.mode === 'farm') {
          const at = this.toWorld(p[0], p[1]);
          if (drag.area) this.farmDrag = this.moveArea(drag.area, at[0] - drag.world[0], at[1] - drag.world[1]);
          this.drawMarks();
          return;
        }
        if (drag.mode === 'pan') {
          this.follow = false;
          const s = this.scale();
          this.center = [drag.center[0] - dx / s, drag.center[1] + dy / s];
          this.layout();
        } else {
          this.drawing.b = this.toWorld(p[0], p[1]);
          this.drawMarks();
        }
      });
      const end = (e, cancelled) => {
        const d = drag;
        drag = null;
        if (!d || !this.map) return;
        if (d.mode === 'farm' || d.mode === 'farmMenu') {
          const moved = this.farmDrag;
          this.farmDrag = null;
          if (cancelled) { this.drawMarks(); return; }
          if (d.mode === 'farmMenu') { if (!d.moved) this.showMenu(this.pointer(e), this.opt.farmMenu?.()); return; }
          if (!d.moved) return this.opt.onFarm?.();
          if (moved) this.opt.onFarmMove?.(moved);
          this.drawMarks();
          return;
        }
        if (d.mode === 'area') {
          const area = this.drawing;
          this.drawing = null;
          this.drawMarks();
          if (cancelled || !d.moved) return;
          const rect = [Math.min(area.a[0], area.b[0]), Math.min(area.a[1], area.b[1]), Math.max(area.a[0], area.b[0]), Math.max(area.a[1], area.b[1])]
            .map((v) => Math.round(v * 10) / 10);
          if (d.block) {
            if (rect[2] - rect[0] < 1 || rect[3] - rect[1] < 1) { this.msg.textContent = 'Daha geniş bir alan çizin.'; return; }
            this.opt.onBlock?.(rect);
            return;
          }
          if (rect[2] - rect[0] < 2 || rect[3] - rect[1] < 2) return;
          this.opt.onArea?.(rect, this.pointer(e));
          return;
        }
        // Sürüklemeden sağ tık: NPC ile konuş / gate'e git (uzaksa yanına yürünür)
        if (d.mode === 'pan') {
          if (cancelled || d.moved || !d.target) return;
          const point = this.pointer(e);
          if (d.target.dataset.gate) return this.opt.onContext?.({ kind: 'gate', id: Number(d.target.dataset.gate), point });
          return this.opt.onContext?.({ kind: d.target.dataset.kind || 'npc', id: Number(d.target.dataset.target), point });
        }
        if (d.mode !== 'click' || cancelled) return;
        const gate = d.target?.dataset.gate, target = d.target?.dataset.target;
        if (gate) return this.opt.onGate?.(Number(gate));
        if (target) return this.opt.onTarget?.(Number(target));
        const p = this.toWorld(...this.pointer(e));
        this.picked = p;
        this.drawMarks();
        this.opt.onPick?.(p[0], p[1]);
      };
      this.view.addEventListener('pointerup', (e) => end(e, false));
      this.view.addEventListener('pointercancel', (e) => end(e, true));
      this.view.addEventListener('pointerleave', () => { this.coord.textContent = ''; });
      this.view.addEventListener('dblclick', (e) => {
        if (!this.map || e.ctrlKey || e.target.closest('[data-target],[data-gate]')) return;
        const p = this.toWorld(...this.pointer(e));
        this.picked = p;
        this.drawMarks();
        this.opt.onGo?.(p[0], p[1]);
      });

      this.root.querySelector('.cp-map-bar').addEventListener('click', (e) => {
        const b = e.target.closest('button[data-map]');
        if (!b) return;
        const kind = b.dataset.map;
        if (kind === 'in') this.setZoom(this.zoom * 1.5);
        else if (kind === 'out') this.setZoom(this.zoom / 1.5);
        else if (kind === 'focus') this.focusSelf();
        else if (kind === 'block') this.setBlockMode(!this.blockMode);
        else if (kind === 'block-undo') this.opt.onBlockAction?.('undo');
        else if (kind === 'block-clear') this.opt.onBlockAction?.('clear');
        else if (kind === 'labels') {
          this.labels = !this.labels;
          b.classList.toggle('active', this.labels);
          try { localStorage.setItem('ko-map-labels', this.labels ? '1' : '0'); } catch { /* depolama yok */ }
          this.drawMarks();
        } else if (kind === 'big') {
          const big = this.root.classList.toggle('big');
          b.textContent = big ? 'Küçült' : 'Büyüt';
        }
      });
      // Sayfa gizliyken biriken olaylar geri dönünce oynatılmaz
      document.addEventListener('visibilitychange', () => {
        if (document.hidden) {
          this.sceneSeq = null;
          this.effects = [];
          this.fx.innerHTML = '';
        }
      });
      document.addEventListener('keydown', (e) => {
        if (e.key === 'Escape' && this.blockMode) { this.setBlockMode(false); return; }
        if (e.key === 'Escape' && this.root.classList.contains('big')) this.root.querySelector('[data-map="big"]').click();
      });
    }

    // Hareket penceresinden girilen nokta haritada gösterilir
    pick(x, z) {
      this.picked = Number.isFinite(x) && Number.isFinite(z) ? [x, z] : null;
      if (this.map) this.drawMarks();
    }
  }

  KO.MapView = MapView;
})();
