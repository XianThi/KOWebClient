'use strict';

// Karakter paneli: canlı durum (status yayını), çevre/parti/sohbet (player.world, 1.5 sn), oyun içi eylemler
// (player.action) ve otomasyon ayarları (/api/automation: Web saklar, Manager uygular).

(async () => {
  const { $, escapeHtml, api, toast, formatNumber } = KO;
  const params = new URLSearchParams(location.search);
  const managerName = params.get('manager') || '';
  const playerName = params.get('player') || '';

  // Klan simgesi (Manager'ın aldığı doku -> web'in kaydettiği PNG) ve kapak unvanı (ACHIEVE_title adı)
  function clanMark(clan, version) {
    const marks = state.world?.progress?.clanMarks || [];
    if (!(clan > 0 && version > 0 && marks.some((m) => m.clanId === clan && m.version === version))) return '';
    return `<img class="cp-mark" alt="" src="/api/clanmark/${encodeURIComponent(managerName)}/${encodeURIComponent(playerName)}/${clan}/${version}" onerror="this.remove()">`;
  }
  function titleTag(id) {
    if (!state.titles) {
      if (!state.titlesLoading) {
        state.titlesLoading = true;
        api('GET', '/api/progress/achievements').then((d) => { state.titles = new Map(d.titles.map((t) => [t.id, t.name])); }).catch(() => { state.titles = new Map(); });
      }
      return '';
    }
    return `<span class="cp-title-tag">${escapeHtml(state.titles.get(id) || `#${id}`)}</span>`;
  }

  const state = {
    player: null,    // status içindeki oyuncu (özet)
    world: null,     // player.world ayrıntısı
    settings: null,  // /api/automation ayarları
    skills: [],      // sınıfın skill listesi
    classId: 0,
    nearTab: 'monsters',
    setTab: 'assistant',
    assistTab: 'general', // Savaş alt sekmesi
    dirty: false,
    dirtySections: new Set(),
    training: { base: 0, at: 0, active: false, timer: 0 }, // eğitim kartı saati
    blocks: { key: 0, areas: [] },                         // bulunulan haritanın geçilmez alanları
  };

  // ------------------------------------------------------------ Yardımcılar

  // Harita: tıklanan nokta Hareket penceresine yazılır, çift tıklama oraya yürütür
  const mapView = new KO.MapView($('mapBox'), {
    onPick: (x, z) => {
      $('mX').value = x.toFixed(1); $('mZ').value = z.toFixed(1);
      if (state.pickPoint && state.settings?.assistant) {
        // Savaş → Atak: "Haritadan nokta seç" sonrası ilk tık sabit AoE noktası olur
        state.pickPoint = false;
        addPoint(x, z);
      }
    },
    onGo: async (x, z) => { if (await trainingMoveOk()) action('move.to', { x: Math.round(x * 10) / 10, z: Math.round(z * 10) / 10 }); },
    onTarget: (id) => action('target.select', { id }),
    onGate: (id) => goGate(id, { kind: 'map' }),
    onMapLoad: () => { if (state.player?.world) renderGates(state.player.world); renderMap(); },
    // Sürüklemeden sağ tık: NPC ile konuş, gate'e git; uzaksa yanına yürünür (mesajla)
    onContext: async ({ kind, id, point }) => {
      if (kind === 'user') return mapView.showMenu(point, playerMenu(id));
      if (kind === 'gate') {
        const gate = activeGates(state.world?.zone ?? state.player?.world?.zone).find((p) => p.id === id);
        const here = state.player?.world?.position || state.world?.position;
        const d = gate && here ? Math.hypot(gate.x - here[0], gate.z - here[2]) : 0;
        const r = await goGate(id, { kind: 'map', point });
        if (r && d > 9) toast(`${gate.name || 'Gate'} uzakta (${fmt1(d)} m), yanına gidiliyor`);
        return;
      }
      if (kind === 'npc') {
        state.talkShop = { npcId: id, until: Date.now() + 15000 };
        const r = await action('npc.talk', { id });
        if (r?.approaching) toast(`NPC uzakta (${fmt1(r.distance)} m), yanına gidiliyor; varınca konuşulacak`);
        if (r) setTimeout(fetchWorld, 400);
        return;
      }
      action('target.select', { id });
    },
    // Ctrl + sürükle: alan seçilir ve eski webdeki gibi menü açılır (burada farm yap / farm ayarları / alanı temizle)
    onArea: (rect, point) => {
      if (!state.settings?.assistant) return toast('Otomasyon ayarları henüz yüklenmedi', true);
      const attack = state.settings.assistant.attack;
      attack.rect = rect;
      delete attack.center;
      markDirty('assistant');
      renderMap();
      if (state.setTab === 'assistant') renderSettings();
      mapView.showMenu(point, farmMenu());
    },
    // Farm merkezi: sol tık burada farm yap, sürükle alanı taşı (kaydedilir), sağ tık menü
    onFarm: () => startFarm(),
    onFarmMove: async (area) => {
      if (!state.settings?.assistant) return;
      const attack = state.settings.assistant.attack;
      if (area.rect) attack.rect = area.rect;
      else attack.center = area.center;
      markDirty('assistant');
      renderMap();
      await save();
      toast('Farm alanı taşındı');
    },
    farmMenu: () => farmMenu(),
    // Geçilmez alanlar: harita (bake) başına kaydedilir, Manager'lara gönderilir; rotalar bu alanlardan geçmez
    onBlock: (rect) => saveBlocks([...(state.blocks.areas || []), rect]),
    onBlockAction: async (kind) => {
      const areas = state.blocks.areas || [];
      if (!areas.length) return toast('Bu haritada geçilmez alan yok', true);
      if (kind === 'clear' && !(await KO.confirm(`Bu haritadaki ${areas.length} geçilmez alan silinsin mi?`, { title: 'Alanları temizle', confirmText: 'Temizle', danger: true }))) return;
      saveBlocks(kind === 'undo' ? areas.slice(0, -1) : []);
    },
  });
  // ---- Eğitim (training): 10+ seviyede otururken sunucu süre / tur / EXP bildirir (WIZ_MINING 18)
  // Fonksiyon bildirimleri: özet, bu satırlardan önce de çizilebilir
  function trainingMoveImmediately() { try { return localStorage.getItem('ko-training-move') !== '0'; } catch { return true; } }
  function trainingClock(sec) {
    const s = Math.max(0, Math.floor(sec));
    const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = s % 60;
    return `${h ? `${h}:` : ''}${String(m).padStart(h ? 2 : 1, '0')}:${String(r).padStart(2, '0')}`;
  }
  function renderTraining(w) {
    const training = state.training;
    const t = w.training || {};
    const box = $('cTraining');
    if (!!t.active !== training.active) {
      training.active = !!t.active;
      if (state.trainingSeen) toast(training.active ? 'Eğitim başladı' : 'Eğitim bitti');
    }
    state.trainingSeen = true;
    if (!t.active) {
      box.hidden = true;
      clearInterval(training.timer);
      training.timer = 0;
      return;
    }
    training.base = t.elapsedSeconds || 0;
    training.at = Date.now();
    if (box.hidden || !box.firstChild) {
      box.innerHTML = `<div class="cp-training-head"><i class="cp-training-pulse"></i><b>Eğitim</b><span class="muted small">oturarak deneyim kazanılıyor</span></div>
        <div class="cp-training-grid">
          <div><em>Süre</em><b data-train="time">0:00</b></div>
          <div><em>Kazanılan EXP</em><b data-train="exp">0</b></div>
          <div><em>Tamamlanan</em><b data-train="count">0</b></div>
        </div>
        <div class="cp-training-foot"><label><input type="checkbox" data-train="move"> Hemen hareket et</label>
          <button class="cp-btn" data-train="stand">Eğitimi bitir</button></div>`;
      box.hidden = false;
    }
    box.querySelector('[data-train="exp"]').textContent = formatNumber(t.experience || 0);
    box.querySelector('[data-train="count"]').textContent = formatNumber(t.count || 0);
    box.querySelector('[data-train="move"]').checked = trainingMoveImmediately();
    const tick = () => { const el = box.querySelector('[data-train="time"]'); if (el) el.textContent = trainingClock(training.base + (Date.now() - training.at) / 1000); };
    tick();
    if (!training.timer) training.timer = setInterval(tick, 1000);
  }
  // "Hemen hareket et" kapalıyken eğitimdeki karakter onaysız yürümez / kalkmaz (istemcinin 40202 sorusu)
  async function trainingMoveOk() {
    if (!state.training.active || trainingMoveImmediately()) return true;
    return KO.confirm('Eğitimi bitirmek istiyor musunuz?', { title: 'Eğitim', confirmText: 'Eğitimi bitir' });
  }
  $('cTraining').addEventListener('change', (e) => {
    if (e.target.dataset.train !== 'move') return;
    try { localStorage.setItem('ko-training-move', e.target.checked ? '1' : '0'); } catch { /* depolama yok */ }
  });
  $('cTraining').addEventListener('click', async (e) => {
    if (e.target.closest('[data-train="stand"]') && (await trainingMoveOk())) action('player.sit', { sit: false });
  });

  // ---- Oyuncuya sağ tık menüsü (eski PlayerMenu / re_minimenu): ticaret, özel mesaj, arkadaş, düello, parti
  function playerMenu(id) {
    const w = state.world || {}, summary = state.player?.world || {};
    const u = (w.userList || []).find((x) => x.id === id);
    if (!u) return [{ header: 'Oyuncu çevrede değil' }];
    const selfId = summary.selfId ?? w.selfId;
    const party = summary.party || [];
    const inParty = party.length > 0;
    const leader = party.some((m) => m.id === selfId && m.leader);
    const member = party.some((m) => m.id === id);
    const sameNation = !summary.nation || u.nation === summary.nation;
    const here = summary.position || w.position;
    const d = here ? Math.hypot(u.position[0] - here[0], u.position[2] - here[2]) : 0;
    const friend = (summary.friends || []).some((f) => f.name === u.name);
    const run = (name, args, done) => async () => { if (await action(name, args)) toast(done); };
    const items = [{ header: `${u.name}${u.level ? ` (${u.level})` : ''}${u.clan ? ` · ${u.clan}` : ''}` },
      { label: 'Hedef al', run: () => action('target.select', { id }) }];
    if (leader && member) items.push({ label: 'Partiden at', run: run('party.kick', { id }, `${u.name} partiden atıldı`) });
    else if (!member) items.push({ label: 'Partiye davet et', disabled: !sameNation || (inParty && !leader) || party.length >= 8,
      title: !sameNation ? 'Parti aynı ulustan olmalı' : inParty && !leader ? 'Yalnız lider davet edebilir' : party.length >= 8 ? 'Parti dolu' : '',
      run: run('party.invite', { name: u.name }, `${u.name} için parti daveti gönderildi`) });
    items.push(
      { label: 'Ticaret', disabled: !sameNation || d > 5, title: !sameNation ? 'Ticaret aynı ulustan olmalı' : d > 5 ? `Oyuncu uzakta (${fmt1(d)} m, en fazla 5 m)` : '',
        run: run('trade.request', { id }, `${u.name} oyuncusuna ticaret isteği gönderildi`) },
      { label: 'Özel mesaj', run: () => { $('chatChannel').value = 'pm'; $('chatTo').hidden = false; $('chatTo').value = u.name; $('chatText').focus(); } },
      { label: 'Arkadaş ekle', disabled: !sameNation || friend, title: !sameNation ? 'Arkadaşlık aynı ulustan olmalı' : friend ? 'Zaten arkadaş' : '',
        run: run('friends.add', { id }, `${u.name} arkadaş listesine eklenmesi istendi`) },
      { label: 'Düello', disabled: isKo1298() || inParty, title: isKo1298() ? '1298 sunucularında desteklenmiyor' : inParty ? 'Partideyken düello daveti gönderilemez' : '',
        run: run('arena.request', { id }, `${u.name} oyuncusuna düello daveti gönderildi`) },
      { label: 'Ekipman', run: () => showGear(id) },
      { label: 'Bildir', disabled: true, title: 'İstemcinin bildirim akışı çözülmedi' },
      { label: 'Engelle', disabled: true, title: 'İstemcinin engelleme akışı çözülmedi' });
    return items;
  }

  // ---- Farm alanı (eski web farm-area.js): başlat, ayarlar, temizle
  function farmMenu() {
    return [
      { label: 'Burada farm yap', run: startFarm },
      { label: 'Farm ayarları', run: openFarmSettings },
      { label: 'Alanı temizle', run: clearFarm },
    ];
  }
  async function startFarm() {
    if (!state.settings?.assistant) return toast('Otomasyon ayarları henüz yüklenmedi', true);
    const s = state.settings.assistant;
    s.attack.enabled = true; // farm burada başlar: bot (saldırı); Aktif / Pasif ayrı
    markDirty('assistant');
    await save();
    if (state.dirtySections.has('assistant')) return;
    const rect = s.attack.rect;
    if (await action('assistant.start')) toast(rect ? `Farm alanı ${Math.round(rect[2] - rect[0])} x ${Math.round(rect[3] - rect[1])} m; asistan başladı` : 'Farm başladı');
  }
  function openFarmSettings() {
    state.setTab = 'assistant';
    state.assistTab = 'area';
    document.querySelectorAll('#setTabs [data-tab]').forEach((b) => b.classList.toggle('active', b.dataset.tab === 'assistant'));
    renderSettings();
    $('setBody').scrollIntoView({ behavior: 'smooth', block: 'start' });
  }
  async function clearFarm() {
    if (!state.settings?.assistant) return;
    const attack = state.settings.assistant.attack;
    // Eski web: alan temizlenince saldırı kapanır, çalışan farm durur
    const running = (state.player?.world?.assistant || state.world?.assistant)?.running;
    delete attack.rect;
    delete attack.center;
    attack.enabled = false;
    markDirty('assistant');
    if (running) await action('assistant.stop');
    await save();
    renderMap();
    toast('Farm alanı temizlendi');
  }

  // Geçilmez alanlar: harita değişince okunur
  async function loadBlocks(key) {
    if (!key || state.blocks.key === key) return;
    state.blocks = { key, areas: [] };
    try {
      const r = await api('GET', `/api/navigation-blocks/${key}`);
      if (state.blocks.key === key) state.blocks.areas = r.areas || [];
    } catch { /* eski web */ }
    renderMap();
  }
  async function saveBlocks(areas) {
    const key = state.blocks.key;
    if (!key) return toast('Harita yüklenmedi', true);
    try {
      const r = await api('PUT', `/api/navigation-blocks/${key}`, { areas });
      state.blocks.areas = r.areas || [];
      renderMap();
      toast(r.applied < r.managers ? `Kaydedildi; ${r.managers - r.applied} Manager eski sürümde (Güncelle gerekli)`
        : 'Geçilmez alanlar kaydedildi. Yeni rotalar bu alanlardan kaçınacak.');
    } catch (err) {
      toast(err.message || 'Alanların kaydı onaylanmadı.', true);
    }
  }

  function isKo1298() {
    return !!(state.player?.world?.isKo1298 || state.player?.world?.navigation?.profile === 'ko_1298');
  }

  function activeProfile() {
    return isKo1298() ? 'ko_1298' : (state.player?.world?.navigation?.profile || '');
  }

  function activeGates(zone) {
    if (Array.isArray(mapView.map?.gates)) return mapView.map.gates;
    if (state.player?.world?.navigation?.profile === 'ko_1298') return [];
    return (state.gameData?.npcPositions || []).filter((p) => p.type === 5 && p.zone === zone);
  }

  function renderMap() {
    const summary = state.player?.world || {};
    loadBlocks(summary.navigation?.bake || 0);
    const w = state.world || {};
    const attack = state.settings?.assistant?.attack;
    titleTag(0); // unvan adları ilk çizimde yüklenir
    // Kendi konumu status özetinden daha sık gelir; çevre ve rota player.world ayrıntısından
    mapView.update(summary, { ...w, position: summary.position || w.position }, {
      level: state.player?.info?.level || 0,
      nation: summary.nation || 0,
      zoneAbility: w.zoneAbility ?? summary.zoneAbility ?? -1,
      selfName: state.player?.info?.characterName || '',
      partyIds: new Set((summary.party || []).map((m) => m.id)),
      gates: activeGates(w.zone ?? summary.zone),
      gate: gateMark(summary.gate || w.gate),
      area: attack ? { rect: attack.rect, center: attack.center || ((summary.assistant || w.assistant)?.running ? (summary.assistant || w.assistant).center : null), radius: attack.radius } : null,
      titleName: (id) => state.titles?.get(id) || '',
      blocks: state.blocks.areas || [],
    });
    $('mapName').textContent = mapView.map ? state.world?.zoneName || '' : '';
  }

  const pct = (a, b) => (b > 0 ? Math.max(0, Math.min(100, (a / b) * 100)) : 0);
  const dist = (a, b) => (a && b ? Math.hypot(a[0] - b[0], a[2] - b[2]) : 0);
  const fmt1 = (v) => (v == null ? '—' : Number(v).toLocaleString('tr-TR', { maximumFractionDigits: 1 }));

  function setBar(fill, text, value, max, label) {
    $(fill).style.width = `${pct(value, max)}%`;
    $(text).textContent = label ?? `${formatNumber(value)} / ${formatNumber(max)}`;
  }

  async function action(name, args = {}, quiet = false) {
    const result = await socket.command(managerName, 'player.action', { name: playerName, action: name, args });
    if (!result.ok) {
      if (!quiet) toast(/Bilinmeyen komut: player.action/.test(result.error || '')
        ? 'Manager sürümü eski: Manager süreçleri sayfasında Güncelle ile yeni sürüme geçirin' : result.error || 'Eylem başarısız', true);
      return null;
    }
    recordActionStep(name, args);
    return result.data;
  }

  // ---- Canlı Kayıt (Live Recorder): oyun içi eylemleri dinamik şablon adımlarına dönüştürür
  const recorder = { active: false, steps: [] };

  function updateRecorderUi() {
    const btn = $('btnRecToggle');
    const saveBtn = $('btnRecSave');
    if (!btn || !saveBtn) return;
    if (recorder.active) {
      btn.textContent = '■ Kaydı Durdur';
      btn.classList.add('btn-danger');
    } else {
      btn.textContent = '● Kayıt Başlat';
      btn.classList.remove('btn-danger');
    }
    saveBtn.hidden = recorder.steps.length === 0;
    const cnt = $('recCount');
    if (cnt) cnt.textContent = String(recorder.steps.length);
  }

  function recordActionStep(name, args = {}) {
    if (!recorder.active) return;
    const w = state.world || state.player?.world || {};
    const zone = w.zone ?? null;
    const pos = Array.isArray(w.position)
      ? { x: Math.round(w.position[0] * 10) / 10, z: Math.round(w.position[2] * 10) / 10 }
      : (w.position ? { x: Math.round(w.position.x * 10) / 10, z: Math.round(w.position.z * 10) / 10 } : null);
    let step = null;

    if (name === 'move.to' && args.x !== undefined && args.z !== undefined) {
      const x = Math.round(Number(args.x) * 10) / 10;
      const z = Math.round(Number(args.z) * 10) / 10;
      step = { type: 'move', label: `Yürü (${x}, ${z})`, params: { zone: zone ?? undefined, x, z, tolerance: 3 } };
    } else if (name === 'gate.go') {
      step = { type: 'gate_warp', label: `Gate${args.warpName ? `: ${args.warpName}` : ''}`, params: { gateId: args.id || undefined, warpId: args.warpId || undefined, warpName: args.warpName || '' } };
    } else if (name === 'warp.select') {
      const entry = (w.gate?.list || []).find((e) => Number(e.id) === Number(args.warpId));
      const prev = recorder.steps[recorder.steps.length - 1];
      if (prev && prev.type === 'gate_warp' && !prev.params.warpId) {
        prev.params.warpId = Number(args.warpId);
        prev.params.warpName = entry?.name || '';
        prev.params.expectedZone = entry?.zone || undefined;
        prev.label = `Gate → ${entry?.name || `Warp #${args.warpId}`}`;
        updateRecorderUi();
        return;
      }
      step = { type: 'gate_warp', label: `Warp → ${entry?.name || args.warpId}`, params: { warpId: Number(args.warpId), warpName: entry?.name || '', expectedZone: entry?.zone || undefined } };
    } else if (name === 'npc.talk') {
      const npc = (w.npcs || []).find((n) => Number(n.id) === Number(args.id));
      step = {
        type: 'npc_talk',
        label: `NPC: ${npc?.name || `#${args.id}`}`,
        params: {
          npcSsid: npc?.ssid || undefined,
          npcName: npc?.name || '',
          zone: zone ?? undefined,
          nearX: pos?.x,
          nearZ: pos?.z,
        },
      };
    } else if (name === 'dialog.select') {
      const opt = (w.dialog?.options || []).find((o) => Number(o.index) === Number(args.index));
      step = {
        type: 'dialog_select',
        label: `Diyalog: ${opt?.text ? opt.text.slice(0, 32) : `Seçenek #${args.index}`}`,
        params: { menuId: opt?.menuId || undefined, textContains: opt?.text || '', fallbackIndex: Number(args.index) },
      };
    } else if (name === 'dialog.close') {
      step = { type: 'dialog_close', label: 'Diyalogu Kapat', params: {} };
    } else if (name === 'shop.buy') {
      step = { type: 'shop_buy', label: `Dükkan Al (#${args.itemId})`, params: { itemId: Number(args.itemId), count: Number(args.count) || 1 } };
    } else if (name === 'shop.sell') {
      step = { type: 'shop_sell', label: `Dükkan Sat (Yuva ${args.slot})`, params: { slot: Number(args.slot), count: Number(args.count) || 1 } };
    } else if (name === 'shop.repair') {
      step = { type: 'shop_repair', label: 'Tamir Et', params: { all: args.all !== false, includeInventory: !!args.includeInventory } };
    } else if (name === 'bank.deposit') {
      step = { type: 'bank_deposit', label: `Bankaya Koy (Yuva ${args.slot})`, params: { count: Number(args.count) || 1 } };
    } else if (name === 'bank.withdraw') {
      step = { type: 'bank_withdraw', label: `Bankadan Al (Yuva ${args.bankSlot})`, params: { count: Number(args.count) || 1 } };
    } else if (name === 'bank.coins') {
      step = { type: args.mode === 'withdraw' ? 'bank_withdraw' : 'bank_deposit', label: `Banka Noah (${args.amount})`, params: { coins: Number(args.amount) } };
    } else if (name === 'player.town') {
      step = { type: 'town', label: 'Town', params: {} };
    } else if (name === 'player.sit') {
      step = { type: 'sit', label: args.sit ? 'Otur' : 'Kalk', params: { sit: !!args.sit } };
    } else if (name === 'item.use') {
      step = { type: 'use_item', label: `Eşya Kullan (#${args.id})`, params: { itemId: Number(args.id) } };
    } else if (name === 'stat.add') {
      step = { type: 'stat_point', label: `Stat Puanı (Tip ${args.type})`, params: { type: Number(args.type), count: Number(args.count) || 1 } };
    } else if (name === 'skill.addPoint') {
      step = { type: 'skill_point', label: `Skill Puanı (Ağaç ${args.tree})`, params: { tree: Number(args.tree), count: Number(args.count) || 1 } };
    } else if (name === 'assistant.start' || name === 'assistant.stop') {
      step = { type: 'assistant', label: name === 'assistant.start' ? 'Bot Başlat' : 'Bot Durdur', params: { mode: name === 'assistant.start' ? 'start' : 'stop' } };
    }

    if (step) {
      recorder.steps.push(step);
      updateRecorderUi();
    }
  }

  $('btnRecToggle')?.addEventListener('click', () => {
    recorder.active = !recorder.active;
    if (recorder.active) toast('Canlı kayıt başladı — yaptığınız oyun içi işlemler kaydediliyor');
    else toast(`Canlı kayıt durduruldu (${recorder.steps.length} adım)`);
    updateRecorderUi();
  });

  $('btnRecSave')?.addEventListener('click', async () => {
    if (!recorder.steps.length) return;
    const w = state.world || state.player?.world || {};
    const is1298 = !!(w.isKo1298 || w.navigation?.profile === 'ko_1298');
    const curZone = w.zone ?? '';
    const curLvl = state.player?.info?.level || 0;
    const listHtml = () => recorder.steps.map((s, i) => `
      <div style="display:flex;justify-content:space-between;align-items:center;padding:4px 8px;border:1px solid var(--border);border-radius:4px;margin-bottom:4px">
        <span><strong>${i + 1}.</strong> ${escapeHtml(s.label || s.type)} <span class="muted small">(${escapeHtml(s.type)})</span></span>
        <button type="button" class="btn btn-sm btn-danger" data-rec-del="${i}">×</button>
      </div>`).join('');

    const saved = await KO.modal({
      title: 'Canlı Kaydı Şablona Aktar',
      wide: true,
      submitText: 'Şablon Olarak Kaydet',
      body: `
        <div class="grid-2" style="gap:10px;margin-bottom:10px">
          <label class="field">Şablon Adı
            <input name="name" required maxlength="80" placeholder="Örn: Moradon Skill Açma">
          </label>
          <label class="field">Protokol Profili
            <select name="profile">
              <option value="any">Tümü (USKO + 1298)</option>
              <option value="ko_1298" ${is1298 ? 'selected' : ''}>Yalnızca KO 1298</option>
              <option value="usko_modern" ${!is1298 ? 'selected' : ''}>Yalnızca USKO</option>
            </select>
          </label>
        </div>
        <label class="field" style="margin-bottom:10px">Açıklama (opsiyonel)
          <input name="description" maxlength="300" placeholder="Canlı kayıttan oluşturuldu">
        </label>
        <div class="inline-form" style="gap:14px;margin-bottom:10px;flex-wrap:wrap">
          <label class="check"><input type="checkbox" name="lockZone" ${curZone !== '' ? 'checked' : ''}> Mevcut bölge önkoşulu ekle (Zone ${escapeHtml(String(curZone))})</label>
          <label class="check"><input type="checkbox" name="lockLvl"> Min. seviye önkoşulu ekle (Lv >= <input name="minLvl" type="number" value="${Math.max(1, curLvl)}" style="width:60px">)</label>
        </div>
        <div class="side-title" style="padding:0 0 6px">Kaydedilen Adımlar</div>
        <div id="recPreview" style="max-height:240px;overflow-y:auto">${listHtml()}</div>
      `,
      onOpen(form) {
        form.querySelector('#recPreview').addEventListener('click', (e) => {
          const btn = e.target.closest('[data-rec-del]');
          if (!btn) return;
          recorder.steps.splice(Number(btn.dataset.recDel), 1);
          form.querySelector('#recPreview').innerHTML = listHtml() || '<div class="muted small">Adım kalmadı.</div>';
          updateRecorderUi();
        });
      },
      async onSubmit(form) {
        if (!recorder.steps.length) throw new Error('Kaydedilecek adım yok');
        const rules = [];
        if (form.lockZone.checked && curZone !== '') rules.push({ field: 'zone', op: '==', value: Number(curZone) });
        if (form.lockLvl.checked) rules.push({ field: 'level', op: '>=', value: Number(form.minLvl.value) || 1 });
        return api('POST', '/api/templates', {
          name: form.name.value.trim(),
          description: form.description.value.trim() || 'Canlı kayıttan oluşturuldu',
          profile: form.profile.value,
          botPolicy: 'pause_resume',
          priority: 50,
          preconditions: { logic: 'AND', rules },
          steps: recorder.steps,
        });
      },
    });
    if (saved) {
      recorder.active = false;
      recorder.steps = [];
      updateRecorderUi();
      toast(`"${saved.name}" şablonu kaydedildi — Şablonlar sayfasından düzenleyip çalıştırabilirsiniz`);
    }
  });

  // ------------------------------------------------------------ Durum (özet)

  function renderSummary() {
    const p = state.player;
    if (!p) {
      $('cSub').textContent = 'Karakter bu Manager\'da yüklü değil';
      return;
    }
    const info = p.info || {};
    const w = p.world || {};
    $('cTitle').textContent = info.characterName || p.name;
    $('itemBody').dataset.owner = info.characterName || ''; // eşya adlarındaki <selfname>
    $('cManager').textContent = `${managerName} · ${p.name}`;
    $('cSub').textContent = p.stage === 'InGame' ? (info.zone || '') : `Oyunda değil (${p.loginStep || p.stage})`;
    // Ad: ölü gri, blink (doğuş koruması) yanıp söner, görünmez soluk (çevre listesindeki gibi)
    const selfClass = [w.dead ? 'is-dead' : '', w.blinking ? 'is-blink' : '', w.invisible ? 'is-invisible' : ''].join(' ');
    $('cTitle').className = selfClass;
    const own = state.world?.progress;
    const ownClan = own?.clan?.id > 0 ? `${clanMark(own.clan.id, own.clan.markVersion)}<span class="cp-clan">${escapeHtml(own.clan.name)}</span> ` : '';
    const ownTitle = own?.titles?.cover ? titleTag(own.titles.cover) : '';
    $('cIdent').innerHTML = `${ownClan}<strong class="${selfClass}">${escapeHtml(info.characterName || p.name)}</strong>${ownTitle} · Lv ${info.level ?? '?'} · ${escapeHtml(info.race || '')} ${escapeHtml(info.class || '')}`;
    setBar('hpFill', 'hpText', info.hp || 0, info.maxHp || 0);
    setBar('mpFill', 'mpText', info.mp || 0, info.maxMp || 0);
    setBar('expFill', 'expText', info.expPercent || 0, 100, `EXP %${fmt1(info.expPercent || 0)}`);

    const mv = w.movement || {};
    const rows = [
      ['Harita', `${escapeHtml(w.zoneName || '—')} (${w.zone ?? '?'})`],
      ['Konum', w.position ? `${fmt1(w.position[0])}, ${fmt1(w.position[2])}` : '—'],
      ['Durum', w.dead ? '<span class="text-err">Ölü</span>' : escapeHtml(info.status || '')],
      ['Noah', formatNumber(info.gold)],
      ['Yürüyüş', mv.moving || mv.pending ? `${escapeHtml(mv.owner || '')} · ${escapeHtml(mv.mode || '')} · ${fmt1(mv.remaining)} m` : 'durgun'],
      ['Harita bake', escapeHtml(w.navigation?.status || '—')],
      ['Büyü', w.combat?.casting ? escapeHtml(w.combat.castingName || String(w.combat.casting)) : '—'],
      ['Loot', w.loot?.enabled ? escapeHtml(w.loot.status || 'bekliyor') : 'kapalı'],
    ];
    $('cState').innerHTML = rows.map(([k, v]) => `<span>${k}</span><span>${v}</span>`).join('');
    if (mv.lastError) $('mInfo').textContent = `Son rota hatası: ${mv.lastError}`;
    renderGates(w);
    const sit = $('btnSit');
    sit.textContent = w.sitting ? 'Kalk' : 'Otur';
    sit.disabled = p.stage !== 'InGame' || !!w.dead;
    $('btnRespawn').hidden = !(p.stage === 'InGame' && w.dead);
    $('bindBox').hidden = !(state.admin && p.stage === 'InGame'); // yalnız ölüyken (mesaj kutusunda "Hayır" denirse)
    checkDeath(p, w);
    renderTraining(w);

    const t = w.target;
    $('tName').textContent = t ? `${t.name || '#' + t.id}` : 'Hedef yok';
    if (t && t.hpKnown) setBar('tFill', 'tText', t.hp, t.maxHp, `%${fmt1(pct(t.hp, t.maxHp))}`);
    else setBar('tFill', 'tText', 0, 1, t ? 'HP bekleniyor' : '');

    const a = w.assistant || {};
    // Aktif / Pasif: destek işleri (profil enabled); Bot: saldırı
    const active = a.active ?? state.settings?.assistant?.enabled ?? false;
    $('aStatus').textContent = `${active ? 'Aktif' : 'Pasif'} · ${a.running ? 'bot çalışıyor' : 'bot durdu'}${(active || a.running) && a.status ? ` · ${a.status}` : ''}`;
    $('btnActive').textContent = active ? 'Aktif' : 'Pasif';
    $('btnActive').classList.toggle('on', !!active);
    $('btnBot').textContent = a.running ? 'Bot: çalışıyor' : 'Bot: durdu';
    $('btnBot').classList.toggle('on', !!a.running);
    const sv = w.services || {};
    $('tripStatus').textContent = sv.active ? `Hizmet: ${sv.status} (${(sv.legs || []).join(', ')})` : sv.attention ? `Hizmet: ${sv.status}` : '';
    renderBuffs(w.buffs || []);
    renderParty(w.party || [], w.partyInvite, w.partyNotice);
    renderTrade(w.trade);
    const profile = activeProfile();
    const ko1298 = isKo1298();
    document.querySelector('#itemTabs [data-tab="vip"]')?.toggleAttribute('hidden', ko1298);
    if (ko1298 && items.tab === 'vip') {
      items.tab = 'bag';
      document.querySelectorAll('#itemTabs [data-tab]').forEach((b) => b.classList.toggle('active', b.dataset.tab === 'bag'));
    }
    KO.icons?.setProfile?.(profile);
    if (w.classId && (w.classId !== state.classId || profile !== state.skillsProfile)) loadSkills(w.classId);
  }

  // Karakter ölünce oyundaki gibi yeniden doğma mesaj kutusu; dirilince (ya da oyundan çıkınca) kendiliğinden kapanır
  function checkDeath(p, w) {
    const dead = p.stage === 'InGame' && !!w.dead;
    if (!dead) {
      state.deathAsked = false;
      KO.messageBox.close('death');
      return;
    }
    if (state.deathAsked) return; // her ölümde bir kez sorulur ("Hayır" sonrası tekrar açılmaz)
    state.deathAsked = true;
    KO.messageBox({
      id: 'death', title: 'Öldünüz', text: `${p.info?.characterName || p.name} öldü.
Bulunduğunuz bölgenin doğuş noktasında yeniden doğmak ister misiniz?`,
      buttons: [{ label: 'Evet', value: true, primary: true }, { label: 'Hayır', value: false }],
    }).then((yes) => { if (yes) action('player.respawn', {}); });
  }

  // Gate'ler: bulunulan haritadaki NpcPosition (NpcType 5) kayıtları; açılan gate'in warp listesi Manager'dan.
  // Warp listesi sayfanın altında değil, tıklanan yerin (düğme / haritadaki gate) yanında açılan pencerede gösterilir.
  let gateKey = '';
  const gateUi = { anchor: null, requested: false, openId: 0, key: '' }; // anchor: {kind: 'button', rect} | {kind: 'map', point?}
  // Haritadaki gate işareti: açık (liste geldi) ya da bekleniyor (gidiliyor / açılıyor)
  function gateMark(g) {
    if (!g?.positionId) return null;
    return { id: g.positionId, open: !!g.list?.length, busy: !!g.busy };
  }
  async function goGate(id, anchor) {
    gateUi.anchor = anchor;
    gateUi.requested = true;
    gateUi.key = '';
    const r = await action('gate.go', id ? { id } : {});
    if (!r) { gateUi.requested = false; return r; }
    if (r.gate) renderGatePopup(r.gate);
    return r;
  }
  function renderGates(w) {
    const gates = activeGates(w.zone)
      .map((p) => ({ ...p, d: w.position ? Math.hypot(p.x - w.position[0], p.z - w.position[2]) : 0 })).sort((a, b) => a.d - b.d);
    const g = w.gate || {};
    renderGatePopup(g);
    const key = JSON.stringify([gates.map((x) => [x.id, Math.round(x.d)]), g]);
    if (key === gateKey) return;
    gateKey = key;
    const rowState = (x) => (g.positionId !== x.id ? '' : g.list?.length ? 'Açık' : g.busy ? 'Gidiliyor…' : '');
    $('gateBox').innerHTML = `${gates.length ? `<table class="cp-list">${gates.map((x) => `<tr${rowState(x) ? ' class="cp-gate-row on"' : ''}><td>${escapeHtml(x.name)}</td><td class="num">${fmt1(x.d)} m</td>
        <td class="act"><button class="cp-btn${rowState(x) ? ' pending' : ''}" data-gate="${x.id}">${rowState(x) || 'Git ve aç'}</button></td></tr>`).join('')}</table>
        <div class="cp-actions"><button class="cp-btn" data-gate="0">En yakın gate'e git</button>${g.busy || g.list?.length ? '<button class="cp-btn" data-gate-close>Bırak</button>' : ''}
        <span class="muted small">${escapeHtml(g.name || '')} ${escapeHtml(g.status || '')}</span></div>`
      : '<div class="muted small">Bu haritada kayıtlı gate yok</div>'}`;
  }
  $('gateBox').addEventListener('click', async (e) => {
    const gate = e.target.closest('[data-gate]');
    if (gate) {
      const id = Number(gate.dataset.gate);
      const r = (gate.closest('tr') || gate).getBoundingClientRect();
      await goGate(id, { kind: 'button', rect: { left: r.left + window.scrollX, right: r.right + window.scrollX, top: r.top + window.scrollY } });
      return;
    }
    if (e.target.closest('[data-gate-close]')) closeGate();
  });

  // Gate penceresi: gidilirken / açılırken bekleme durumu, liste gelince hedefler; kapatınca gate.close
  async function closeGate() {
    gateUi.requested = false;
    gateUi.anchor = null;
    $('gatePop').hidden = true;
    gateUi.key = '';
    await action('gate.close');
  }
  function placeGatePopup(pop, g) {
    const a = gateUi.anchor || { kind: 'map' };
    const width = pop.offsetWidth, height = pop.offsetHeight;
    const vw = document.documentElement.clientWidth, vh = window.innerHeight;
    let x, y;
    if (a.kind === 'button' && a.rect) {
      // Düğmenin satırının sağı (sığmazsa solu); sayfa koordinatı
      const r = a.rect, sx = window.scrollX, sy = window.scrollY;
      x = r.right + 8 + width <= sx + vw ? r.right + 8 : r.left - 8 - width;
      x = Math.max(sx + 8, Math.min(sx + vw - width - 8, x));
      y = Math.max(sy + 8, Math.min(sy + vh - height - 8, r.top));
      pop.style.left = `${Math.round(x)}px`;
      pop.style.top = `${Math.round(y)}px`;
      return;
    } else {
      // Haritada gate işaretinin yanı (işaret görünmüyorsa harita ortası)
      const view = mapView.view?.getBoundingClientRect();
      const pos = activeGates(state.world?.zone ?? state.player?.world?.zone).find((p) => p.id === g.positionId);
      let p = a.point;
      if (pos && mapView.map) p = mapView.toScreen(pos.x, pos.z);
      if (view && p && p[0] >= 0 && p[1] >= 0 && p[0] <= view.width && p[1] <= view.height) {
        x = view.left + p[0] + 16;
        y = view.top + p[1] - 20;
        if (x + width > vw) x = view.left + p[0] - 16 - width;
      } else if (view) {
        x = view.left + (view.width - width) / 2;
        y = view.top + Math.max(8, (view.height - height) / 2);
      } else {
        x = (vw - width) / 2;
        y = vh * 0.2;
      }
    }
    x = Math.max(8, Math.min(vw - width - 8, x));
    y = Math.max(8, Math.min(vh - height - 8, y));
    pop.style.left = `${Math.round(x + window.scrollX)}px`;
    pop.style.top = `${Math.round(y + window.scrollY)}px`;
  }
  function renderGatePopup(g) {
    const pop = $('gatePop');
    const list = g.list || [];
    // Liste kendiliğinden (otomatik ışınlanma / başka sekmeden) gelse de pencere açılır
    if (list.length && g.positionId) gateUi.requested = true;
    if (!g.positionId) gateUi.requested = false;
    // Gate 0x55 seçim penceresiyle cevap verdiyse NPC penceresi zaten açılır
    const dialogOpen = !!state.world?.dialog?.open;
    const show = gateUi.requested && !!g.positionId && (list.length || g.busy || !dialogOpen);
    if (!show) {
      if (!pop.hidden) pop.hidden = true;
      gateUi.key = '';
      gateUi.openId = 0;
      return;
    }
    const gold = state.player?.info?.gold ?? Infinity;
    const key = JSON.stringify([g.positionId, g.status, g.busy, list, gold === Infinity ? -1 : gold]);
    if (key === gateUi.key && !pop.hidden) return;
    const wasHidden = pop.hidden;
    gateUi.key = key;
    let justOpened = false;
    if (list.length && gateUi.openId !== g.positionId) {
      gateUi.openId = g.positionId;
      justOpened = true;
      toast(`${g.name || 'Gate'} açıldı — hedef seçin`);
      pop.classList.remove('opened');
      void pop.offsetWidth; // açılma vurgusu yeniden oynasın
      pop.classList.add('opened');
    } else if (!list.length) gateUi.openId = 0;
    const failed = !g.busy && !list.length;
    pop.innerHTML = `<div class="cp-dlg-head"><b>${escapeHtml(g.name || 'Gate')}</b>
        <button type="button" class="cp-btn" data-gate-close title="Gate işlemini bırak">×</button></div>
      ${list.length ? `<div class="cp-warps">${list.map((x) => `<button type="button" class="cp-warp${x.cost > gold ? ' poor' : ''}" data-warp="${x.id}"
          title="${escapeHtml(x.description || '')}${x.cost > gold ? ' (Noah yetmiyor)' : ''}"><b>${escapeHtml(x.name)}</b><span>${formatNumber(x.cost)} Noah</span></button>`).join('')}</div>
        <div class="muted small cp-gate-st">${escapeHtml(g.status || '')}</div>`
        : `<div class="cp-gate-st${failed ? ' text-err' : ' cp-gate-wait'}">${escapeHtml(g.status || 'Gate\'e gidiliyor')}${failed ? '' : '…'}</div>`}`;
    pop.hidden = false;
    if (wasHidden) {
      pop.classList.remove('show');
      void pop.offsetWidth;
      pop.classList.add('show');
    }
    if (wasHidden || justOpened) placeGatePopup(pop, g);
  }
  $('gatePop').addEventListener('click', async (e) => {
    const warp = e.target.closest('[data-warp]');
    if (warp) await action('warp.select', { warpId: Number(warp.dataset.warp) });
    else if (e.target.closest('[data-gate-close]')) closeGate();
  });

  const iconCache = new Map();
  async function skillIcons(ids) {
    const missing = ids.filter((id) => !iconCache.has(id));
    if (missing.length) {
      try {
        const list = await api('POST', '/api/tooltip/skills', { ids: missing, profile: activeProfile() || undefined });
        list.forEach((s, i) => iconCache.set(missing[i], s.ok ? s.icon : null));
      } catch { missing.forEach((id) => iconCache.set(id, null)); }
    }
  }

  let buffKey = '';
  async function renderBuffs(buffs) {
    const key = buffs.map((b) => `${b.skillId}:${b.remaining}`).join(',');
    if (key === buffKey) return;
    buffKey = key;
    await skillIcons(buffs.map((b) => b.skillId));
    $('cBuffs').innerHTML = buffs.map((b) => `<div class="cp-buff" data-skill="${b.skillId}" data-name="${escapeHtml(b.name || '')}"
      title="${escapeHtml(b.name)} · ${b.skillId}&#10;Çift tık: iptal et · Tık: menü" style="background-image:url('${iconCache.get(b.skillId) || ''}')">
      ${b.remaining >= 0 ? `<i>${b.remaining}</i>` : ''}</div>`).join('');
  }

  function renderParty(members, invite, notice) {
    $('partyList').innerHTML = members.length
      ? members.map((m) => `<div class="cp-member${m.leader ? ' leader' : ''}"><span><b>${escapeHtml(m.name)}</b> · Lv ${m.level}</span>
          <div class="cp-bar hp"><span style="width:${pct(m.hp, m.maxHp)}%"></span><em>%${Math.round(pct(m.hp, m.maxHp))}</em></div></div>`).join('')
      : '<div class="muted small">Partide değil</div>';
    if (notice) $('partyList').insertAdjacentHTML('beforeend', `<div class="muted small cp-party-notice">${escapeHtml(notice)}</div>`);
    const box = $('partyInvite');
    box.hidden = !invite;
    if (invite) {
      box.innerHTML = `<span>${escapeHtml(invite.name)} partiye davet ediyor</span>
        <button class="cp-btn primary" data-party="1">Kabul</button><button class="cp-btn" data-party="0">Reddet</button>`;
    }
  }

  function renderTrade(tr) {
    const box = $('tradeBox');
    if (!box) return;
    const ph = tr?.phase || 'idle';
    if (!tr || ph === 'idle' || ph === 'done' || ph === 'cancelled' || ph === 'failed') {
      box.hidden = true;
      return;
    }
    box.hidden = false;
    const who = escapeHtml(tr.otherName || (tr.otherId ? `#${tr.otherId}` : 'Oyuncu'));
    if (ph === 'incoming') {
      box.innerHTML = `<span><strong>${who}</strong> takas isteği gönderdi</span>
        <button class="cp-btn primary" data-trade-act="accept">Kabul</button>
        <button class="cp-btn" data-trade-act="decline">Reddet</button>`;
    } else if (ph === 'waiting_agree') {
      box.innerHTML = `<span><strong>${who}</strong> takas yanıtı bekleniyor…</span>
        <button class="cp-btn" data-trade-act="cancel">İptal</button>`;
    } else if (ph === 'open' || ph === 'decided') {
      const otherParts = [];
      if (tr.otherCoins > 0) otherParts.push(`${formatNumber(tr.otherCoins)} Noah`);
      for (const o of tr.otherOffers || []) otherParts.push(`#${o.itemId}${o.count > 1 ? ` ×${o.count}` : ''}`);
      const status = tr.myDecided ? 'Onayladınız, karşı taraf bekleniyor…' : (tr.otherDecided ? 'Karşı taraf onayladı ✓' : 'Açık');
      box.innerHTML = `<div style="display:flex;flex-direction:column;gap:4px;width:100%">
        <div><strong>Takas: ${who}</strong> <span class="muted small">(${status})</span></div>
        <div class="muted small">Karşı taraf: ${otherParts.length ? escapeHtml(otherParts.join(', ')) : 'henüz bir şey koymadı'}</div>
        <div class="cp-row" style="gap:6px">
          <button class="cp-btn primary" data-trade-act="decide" ${tr.myDecided ? 'disabled' : ''}>Onayla (OK)</button>
          <button class="cp-btn" data-trade-act="cancel">İptal</button>
        </div>
      </div>`;
    }
  }

  // ------------------------------------------------------------ Ayrıntı (player.world)

  async function pollWorld() {
    await fetchWorld();
    setTimeout(pollWorld, 1500);
  }

  async function fetchWorld() {
    if (state.player?.stage === 'InGame' && !document.hidden) {
      const result = await socket.command(managerName, 'player.world', { name: playerName });
      if (result.ok) {
        const potionKey = JSON.stringify(result.data.potions || {}) + JSON.stringify(result.data.skillBlocks || {});
        const potionsChanged = potionKey !== state.potionKey;
        state.potionKey = potionKey;
        state.world = result.data;
        state.worldError = '';
        // İksir listesi değişince Savaş sekmesi yenilenir (odaktaki alan yoksa)
        if (potionsChanged && state.setTab === 'assistant' && !$('setBody').contains(document.activeElement)) renderSettings();
        // Araçlar sekmesi: puanlar / oturum / genie değişince yenilenir
        const pw = state.player?.world || {};
        const toolsKey = JSON.stringify([pw.points, pw.session, pw.genie, pw.mining]);
        if (toolsKey !== state.toolsKey) {
          state.toolsKey = toolsKey;
          if (state.setTab === 'tools') renderSettings();
        }
        renderNear();
        renderMap();
        renderChat();
        renderDialog();
        // Konuşulan NPC satıcıysa sunucu dükkan açar (WIZ_TRADE_NPC), bankacıysa Inn menüsü -> depo açılır:
        // Eşyalar → Dükkan / Banka sekmesine geçilir
        const talk = state.talkShop, npc = npcInfo();
        if (talk && Date.now() > talk.until) state.talkShop = null;
        else if (talk && (npc.kind === 'shop' || npc.kind === 'bank') && npc.open && npc.npcId === talk.npcId) {
          state.talkShop = null;
          showItemsTab(npc.kind);
          toast(npc.kind === 'bank' ? 'Banka açıldı' : 'Dükkan açıldı');
        }
      } else if (result.error !== state.worldError) {
        // Eski Manager sürümünde player.world / player.action yoktur
        state.worldError = result.error || 'Ayrıntı alınamadı';
        const outdated = /Bilinmeyen komut/.test(state.worldError);
        $('nearList').innerHTML = `<div class="text-warn small">${outdated
          ? 'Manager sürümü bu paneli desteklemiyor. Manager süreçleri sayfasında Güncelle ile yeni sürüme geçirin.'
          : escapeHtml(state.worldError)}</div>`;
      }
    }
  }

  // ------------------------------------------------------------ NPC / görev penceresi
  // Manager kimlikleri gönderir (konuşma, menü, görev, değişim eşyaları); metinler /api/progress/dialog ile Data.db'den.
  const dialogCache = new Map();
  const dialogUi = { seq: 0, reward: null, bonus: null, page: 0, key: '', itemsSeq: 0, monsterSeq: 0, resultSeq: null };
  const QUEST_STATUS = { 0: 'Yeni', 1: 'Sürüyor', 2: 'Bitti', 3: 'Teslime hazır', 4: 'Yeni' };
  function dialogIds(w) {
    const d = w.dialog || {};
    const items = new Set(), mobs = new Set(), menus = new Set(), guides = new Set();
    for (const o of d.options || []) { if (o.questId) { if (o.guideId > 0) guides.add(o.guideId); } else menus.add(o.id); }
    if (d.guideId > 0) guides.add(d.guideId);
    const addItems = (rows) => (rows || []).forEach((r) => { items.add(r.itemId); (r.targets || []).forEach((t) => mobs.add(t)); });
    addItems(d.requirements); addItems(d.rewards); addItems(d.bonusRewards);
    (d.pages || []).forEach((p) => { addItems(p.requirements); addItems(p.rewards); });
    addItems(w.questItems?.items);
    return { talk: d.talkId || 0, menus: [...menus], guides: [...guides], items: [...items], mobs: [...mobs],
      npcs: d.npcSsid ? [d.npcSsid] : [], desc: w.questMonster?.descriptionId || 0, profile: activeProfile() };
  }
  async function dialogTexts(ids) {
    const key = JSON.stringify(ids);
    if (dialogCache.has(key)) return dialogCache.get(key);
    const q = new URLSearchParams();
    for (const [k, v] of Object.entries(ids)) q.set(k, Array.isArray(v) ? v.join(',') : String(v));
    try {
      const data = await api('GET', `/api/progress/dialog?${q}`);
      if (dialogCache.size > 64) dialogCache.clear();
      dialogCache.set(key, data);
      return data;
    } catch { return null; }
  }
  const selfText = (t) => escapeHtml(String(t ?? '').replace(/<selfname>/gi, state.player?.info?.characterName || ''))
    .replace(/\n|\r\n|\n/g, '<br>');
  function itemRow(r, t, choose) {
    const name = r.kind === 'monster'
      ? (r.targets || []).map((m) => t?.mobs?.[m] || `#${m}`).filter((v, i, a) => a.indexOf(v) === i).join(' / ')
      : t?.items?.[r.itemId] || `#${r.itemId}`;
    const count = r.kind === 'monster' ? `${formatNumber(r.count)} öldür` : r.count > 1 || r.itemId >= 900000000 ? formatNumber(r.count) : '';
    const icon = r.kind === 'monster' || r.itemId >= 900000000 ? '' : KO.icons?.item ? KO.icons.item(r.itemId, { size: 'xs' }) : '';
    const radio = choose ? `<input type="radio" name="${choose.name}" value="${r.slot}" ${choose.value === r.slot ? 'checked' : ''}>` : '';
    return `<label class="cp-dlg-item${r.premium ? ' premium' : ''}">${radio}${icon}<span>${escapeHtml(name)}</span><em>${count}</em></label>`;
  }
  async function renderDialog() {
    const box = $('npcDialog');
    const w = state.world || {};
    const d = w.dialog;
    const progress = w.progress || {};
    // Görev hata sonucu (64/13): değişince bildirilir
    if (dialogUi.resultSeq === null) dialogUi.resultSeq = progress.questResultSeq || 0;
    else if ((progress.questResultSeq || 0) > dialogUi.resultSeq) {
      dialogUi.resultSeq = progress.questResultSeq;
      if (progress.questResult) toast(progress.questResult, true);
    }
    const items = w.questItems?.seq > dialogUi.itemsSeq ? w.questItems : null;
    const monster = w.questMonster?.seq > dialogUi.monsterSeq ? w.questMonster : null;
    const talk = w.npcTalk || {};
    const visible = (d && (d.open || d.pending)) || items || monster || talk.waiting;
    if (!visible) { box.hidden = true; dialogUi.key = ''; return; }
    const ids = dialogIds(w);
    const t = await dialogTexts(ids);
    const key = JSON.stringify([d, items?.seq, monster?.seq, talk, !!t, dialogUi.reward, dialogUi.bonus, dialogUi.page]);
    if (key === dialogUi.key) return;
    dialogUi.key = key;
    if (d && d.seq !== dialogUi.seq) { dialogUi.seq = d.seq; dialogUi.reward = null; dialogUi.bonus = null; dialogUi.page = 0; }
    const npcName = d?.npcName || (d?.npcSsid ? t?.npcs?.[d.npcSsid] : '') || 'NPC';
    let body = '';
    if (d && (d.open || d.pending)) {
      const text = d.talkId ? t?.talk : '';
      if (text) body += `<div class="cp-dlg-text">${selfText(text)}</div>`;
      const pending = d.pending ? '<div class="cp-dlg-wait">Sunucu yanıtı bekleniyor…</div>' : '';
      if (d.kind === 'questList') {
        body += (d.options || []).length ? `<div class="cp-dlg-list">${d.options.map((o) => `<button class="cp-dlg-opt" data-dlg-quest="${o.questId}" ${d.pending ? 'disabled' : ''}>
            <span>${escapeHtml(t?.guides?.[o.guideId]?.title || `Görev ${o.questId}`)}</span><small class="st${o.status}">${QUEST_STATUS[o.status] || ''}</small></button>`).join('')}</div>`
          : '<div class="muted small">Bu NPC\'de şu an alınabilecek görev yok.</div>';
      } else if (d.kind === 'npc') {
        body += `<div class="cp-dlg-list">${(d.options || []).map((o) => {
          const label = o.questId ? t?.guides?.[o.guideId]?.title || `Görev ${o.questId}` : t?.menus?.[o.id] || `Seçenek ${o.id}`;
          return `<button class="cp-dlg-opt" data-dlg-index="${o.index}" ${d.pending ? 'disabled' : ''}><span>${escapeHtml(label)}</span>${o.questId ? `<small class="st${o.status}">${QUEST_STATUS[o.status] || ''}</small>` : ''}</button>`;
        }).join('')}</div>`;
      } else {
        // Tohum (55/1, 6, 8) ve görev penceresi (55/4, 5)
        const guide = t?.guides?.[d.guideId];
        const ready = d.questStatus === 1 || d.questStatus === 3;
        body += `<div class="cp-dlg-quest"><b>${escapeHtml(guide?.title || (d.questId ? `Görev ${d.questId}` : ''))}</b>
          <span class="cp-tag">${QUEST_STATUS[d.questStatus] || ''}</span>
          ${guide ? `<p>${selfText(ready ? guide.accepted || guide.available : guide.available || guide.accepted)}</p>` : ''}</div>`;
        const pages = d.pages || [];
        const page = pages.length ? pages[Math.min(dialogUi.page, pages.length - 1)] : null;
        const reqs = page ? page.requirements : d.requirements;
        const rewards = page ? page.rewards : d.rewards;
        if (pages.length > 1) body += `<div class="cp-dlg-pages"><button class="cp-btn cp-mini" data-dlg-page="-1">‹</button>
          <span>${Math.min(dialogUi.page, pages.length - 1) + 1} / ${pages.length}</span><button class="cp-btn cp-mini" data-dlg-page="1">›</button></div>`;
        if ((reqs || []).length) body += `<div class="cp-dlg-sec">Gereken</div>${reqs.map((r) => itemRow(r, t)).join('')}`;
        if ((rewards || []).length) body += `<div class="cp-dlg-sec">Ödül${d.rewardChoice ? ' (birini seçin)' : ''}</div>
          ${rewards.map((r) => itemRow(r, t, d.rewardChoice ? { name: 'dlgReward', value: dialogUi.reward } : null)).join('')}`;
        if ((d.bonusRewards || []).length) body += `<div class="cp-dlg-sec">Ek ödül${d.bonusRewardChoice ? ' (birini seçin)' : ''}</div>
          ${d.bonusRewards.map((r) => itemRow(r, t, d.bonusRewardChoice ? { name: 'dlgBonus', value: dialogUi.bonus } : null)).join('')}`;
        const objectives = w.questObjectives?.[d.questId];
        if (objectives?.rows?.length) body += `<div class="cp-dlg-sec">İlerleme</div>${objectives.rows.map((o) => `<div class="cp-dlg-item"><span>${escapeHtml(
          o.kind === 'monster' ? t?.mobs?.[o.id] || `Yaratık #${o.id}` : t?.items?.[o.id] || `#${o.id}`)}</span><em>${formatNumber(o.current)} / ${formatNumber(o.required)}</em></div>`).join('')}`;
        const note = d.narrativeOnly ? 'Hikaye bildirimi: yanıt gerekmez.'
          : d.automatic ? 'Kendiliğinden görev bildirimi: buradan kabul / teslim edilmez.'
          : d.operation === 'inspect' ? 'Yalnız bilgi: görev şu an bu pencereden kabul / teslim edilemez.' : '';
        if (note) body += `<div class="muted small">${note}</div>`;
        const completion = d.kind === 'questViewer' && d.subtype === 5;
        const buttons = completion
          ? [`<button class="cp-btn primary" data-dlg-index="0" ${d.narrativeOnly || d.pending ? 'disabled' : ''}>Tamamla</button>`, '<button class="cp-btn" data-dlg-index="1">Vazgeç</button>']
          : d.narrativeOnly ? [] : (d.options || []).map((o) => {
            const blocked = o.index === 0 && (d.operation === 'inspect' || d.automatic);
            const label = t?.menus?.[o.id] || (o.index === 0 ? (d.operation === 'turn-in' ? 'Teslim et' : 'Kabul et') : 'Reddet');
            return `<button class="cp-btn${o.index === 0 ? ' primary' : ''}" data-dlg-index="${o.index}" ${blocked || d.pending ? 'disabled' : ''}>${escapeHtml(label)}</button>`;
          });
        body += `<div class="cp-actions">${buttons.join('')}</div>`;
      }
      body += pending;
    } else if (talk.waiting) {
      body += `<div class="cp-dlg-wait">${escapeHtml(talk.result || 'NPC yanıtı bekleniyor…')}</div>`;
    }
    if (items) body += `<div class="cp-dlg-card"><div class="cp-dlg-sec">Ödül özeti <button class="cp-btn cp-mini" data-dlg-seen="items">×</button></div>
      ${(items.items || []).map((r) => itemRow(r, t)).join('') || '<div class="muted small">Boş</div>'}</div>`;
    if (monster) body += `<div class="cp-dlg-card"><div class="cp-dlg-sec">${escapeHtml(t?.desc?.name || 'Bilgi')} <button class="cp-btn cp-mini" data-dlg-seen="monster">×</button></div>
      ${t?.desc ? `<p>${selfText(t.desc.description)}</p><div class="muted small">${selfText(t.desc.location)}</div>` : `<div class="muted small">Kayıt #${monster.descriptionId} Data.db'de yok</div>`}</div>`;
    const status = talk.waiting && d?.pending && !d?.open ? `<span class="muted small">${escapeHtml(talk.result || '')}</span>` : '';
    box.innerHTML = `<div class="cp-dlg-head"><b>${escapeHtml(npcName)}</b>${status}<button class="cp-btn cp-mini" data-dlg-close>×</button></div>${body}`;
    box.hidden = false;
  }
  async function dialogAction(name, args) {
    const r = await action(name, args);
    dialogUi.key = '';
    setTimeout(fetchWorld, 250);
    return r;
  }
  $('npcDialog').addEventListener('change', (e) => {
    if (e.target.name === 'dlgReward') dialogUi.reward = Number(e.target.value);
    if (e.target.name === 'dlgBonus') dialogUi.bonus = Number(e.target.value);
  });
  $('npcDialog').addEventListener('click', async (e) => {
    const d = state.world?.dialog;
    const quest = e.target.closest('[data-dlg-quest]');
    const index = e.target.closest('[data-dlg-index]');
    const page = e.target.closest('[data-dlg-page]');
    const seen = e.target.closest('[data-dlg-seen]');
    if (e.target.closest('[data-dlg-close]')) {
      if (state.world?.questItems) dialogUi.itemsSeq = state.world.questItems.seq || 0;
      if (state.world?.questMonster) dialogUi.monsterSeq = state.world.questMonster.seq || 0;
      if (d && (d.open || d.pending)) await dialogAction('dialog.close');
      dialogUi.key = '';
      renderDialog();
    } else if (seen) {
      if (seen.dataset.dlgSeen === 'items') dialogUi.itemsSeq = state.world?.questItems?.seq || 0;
      else dialogUi.monsterSeq = state.world?.questMonster?.seq || 0;
      dialogUi.key = '';
      renderDialog();
    } else if (page) {
      const n = (d?.pages || []).length;
      dialogUi.page = Math.max(0, Math.min(n - 1, dialogUi.page + Number(page.dataset.dlgPage)));
      renderDialog();
    } else if (quest) await dialogAction('quest.select', { questId: Number(quest.dataset.dlgQuest) });
    else if (index) {
      const args = { index: Number(index.dataset.dlgIndex) };
      if (d?.kind === 'questViewer' && d.subtype === 5 && args.index === 0) {
        if (d.rewardChoice) { if (dialogUi.reward == null) return toast('Önce bir ödül seçin', true); args.rewardChoice = dialogUi.reward; }
        if (d.bonusRewardChoice) { if (dialogUi.bonus == null) return toast('Önce bir ek ödül seçin', true); args.bonusRewardChoice = dialogUi.bonus; }
      }
      await dialogAction('dialog.select', args);
    }
  });

  // Fare listedeyken yeniden çizilmez (tıklanan düğme değişmesin); ayrılınca son durum çizilir
  let nearHover = false;
  $('nearList').addEventListener('mouseenter', () => { nearHover = true; });
  $('nearList').addEventListener('mouseleave', () => { nearHover = false; renderNear(); });

  function renderNear(force = false) {
    const w = state.world;
    if (!w) return;
    // Sekme sayıları liste üzerinde gezinilirken de güncellenir
    const npcs = w.npcList || [];
    const monsterCount = npcs.filter((n) => n.monster).length;
    const counts = { monsters: monsterCount, npcs: npcs.length - monsterCount, users: (w.userList || []).length };
    document.querySelectorAll('#nearTabs [data-count]').forEach((el) => { el.textContent = `(${counts[el.dataset.count]})`; });
    if (nearHover && !force) return;
    const here = w.position;
    const targetId = w.target?.id;
    let rows;
    if (state.nearTab === 'users') rows = (w.userList || []).map((u) => ({ ...u, kind: 'user' }));
    else rows = (w.npcList || []).filter((n) => (state.nearTab === 'monsters') === !!n.monster).map((n) => ({ ...n, kind: 'npc' }));
    rows.forEach((r) => { r.d = dist(r.position, here); });
    // NPC yetenekleri: dükkan = sellingGroup x 1000 Data.db dükkan listesinde; banka = NpcPosition Banka kaydıyla aynı ad
    // ya da oyundaki bankacı adlandırması ([Inn Hostess])
    const shopGroups = new Set(state.gameData?.shopGroups || []);
    const bankNames = new Set((state.gameData?.npcPositions || []).filter((p) => p.type === 3).map((p) => p.name.toLowerCase()));
    for (const r of rows) {
      if (r.kind !== 'npc' || r.monster) continue;
      r.hasShop = r.sellingGroup > 0 && (isKo1298() || shopGroups.has(r.sellingGroup * 1000));
      r.hasBank = bankNames.has(String(r.name || '').toLowerCase()) || /inn hostess/i.test(r.name || '') || r.type === 31;
    }
    rows.sort((a, b) => a.d - b.d);
    const filter = state.settings?.assistant?.attack?.monsterIds || [];
    const gd = state.gameData || {};
    // Ad rengi duruma göre: ölü gri, blink (doğuş koruması) yanıp söner, görünmez soluk; oturuyor etiketi
    const stateClass = (r) => [r.dead ? 'is-dead' : '', r.blinking ? 'is-blink' : '', r.invisible ? 'is-invisible' : ''].join(' ');
    const stateTags = (r) => [r.dead ? 'ölü' : '', r.sitting ? 'oturuyor' : '', r.blinking ? 'blink' : '', r.invisible ? 'görünmez' : '', r.special ? 'özel' : '']
      .filter(Boolean).map((t) => `<span class="cp-tag">${t}</span>`).join('');
    const nameCell = (r) => {
      if (r.kind !== 'user') return `<b class="cp-actor ${r.monster ? 'monster' : 'npc'} ${stateClass(r)}">${escapeHtml(r.name || `#${r.ssid}`)}</b>${stateTags(r)}`;
      const nation = r.nation === 1 ? 'karus' : r.nation === 2 ? 'elmorad' : '';
      // Oyundaki gibi: klan adı üstte kırmızı, lider ise adın altında yeşil çizgi; ulusal rütbe rozeti
      const rank = r.nationalRank ? `<span class="cp-rank t${r.nationalRankType}" title="Ulusal rütbe ${r.nationalRank}">${r.nationalRank}</span>` : '';
      return `${r.clan ? `<div class="cp-clan">${clanMark(r.clanId, r.clanMarkVersion)}${escapeHtml(r.clan)}</div>` : ''}
        ${rank}<b class="cp-user ${nation} ${stateClass(r)}${r.clanLeader ? ' leader' : ''}">${escapeHtml(r.name)}</b>${r.coverTitle ? titleTag(r.coverTitle) : ''}${stateTags(r)}
        <div class="muted small">${escapeHtml(gd.races?.[r.race] || '')} ${escapeHtml(gd.classes?.[r.classId % 100] || '')}</div>`;
    };
    const allowedParty = state.settings?.requests?.party?.allowedNames || [];
    $('nearList').innerHTML = rows.length ? `<table>${rows.slice(0, 120).map((r) => `<tr class="${r.id === targetId ? 'selected' : ''}">
        <td class="name">${nameCell(r)}</td>
        <td class="num">Lv ${r.level}</td>
        <td class="num">${fmt1(r.d)} m<div class="cp-pos">${fmt1(r.position[0])}, ${fmt1(r.position[1])}, ${fmt1(r.position[2])}</div></td>
        <td class="act">
          <button class="cp-btn" data-target="${r.id}">Hedef</button>
          <button class="cp-btn" data-go="${r.position[0]},${r.position[2]}">Git</button>
          ${r.kind === 'user' ? `<button class="cp-btn" data-gear="${r.id}">Ekipman</button>
            <button class="cp-btn" data-invite="${escapeHtml(r.name)}">Parti at</button>
            <button class="cp-btn" data-trade="${r.id}">Trade at</button>
            <button class="cp-btn" data-pm="${escapeHtml(r.name)}">PM at</button>
            <button class="cp-btn" data-allow="${escapeHtml(r.name)}">${allowedParty.includes(r.name) ? 'Parti listesinden çıkar' : 'Parti listesine ekle'}</button>` : ''}
          ${r.kind === 'npc' && !r.monster ? `<button class="cp-btn" data-talk="${r.id}">Konuş</button>` : ''}
          ${r.hasShop ? `<button class="cp-btn" data-shop="${r.id}" title="Dükkan grubu ${r.sellingGroup * 1000}">Dükkan</button>` : ''}
          ${r.hasBank ? `<button class="cp-btn" data-bank="${r.id}">Banka</button>` : ''}
          ${r.monster ? `<button class="cp-btn" data-filter="${r.ssid}">${filter.includes(r.ssid) ? 'Atak listesinden kaldır' : 'Atak listesine ekle'}</button>` : ''}
          ${r.hasShop || r.hasBank ? `<button class="cp-btn" data-service='${escapeHtml(JSON.stringify({ ssid: r.ssid, zone: w.zone, x: r.position[0], z: r.position[2], name: r.name }))}'>Hizmet</button>` : ''}
        </td></tr>`).join('')}</table>` : '<div class="muted small">Kayıt yok</div>';
  }

  // Oyuncunun görünen ekipmanı (user-in kaydı): ikonlar tooltip'li div ızgarada
  const GEAR_LABELS = { 6: 'Sağ el', 7: 'Sol el' };
  function showGear(id) {
    const u = (state.world?.userList || []).find((x) => x.id === id);
    if (!u) return;
    const slot = (item, label) => `<div class="ko-slot${item ? '' : ' vacant'}" data-label="${escapeHtml(label || '')}">${item ? KO.icons.item(item.id, { context: 'equipment', dur: item.durability, flag: item.flag }) : ''}</div>`;
    const equipment = Array.from({ length: 8 }, (_, i) => slot(u.equipment.find((x) => x.slot === i), GEAR_LABELS[i]));
    const cosmetics = Array.from({ length: 9 }, (_, i) => slot(u.cosmetics.find((x) => x.slot === i), ''));
    const gd = state.gameData || {};
    // Oyuncu bilgisi (klan lideri, NP, rütbe) sunucudan istenir; yanıt gelince pencereye yazılır
    if (!isKo1298()) action('user.inspect', { name: u.name }, true);
    const fillInfo = async (tries = 0) => {
      const box = document.querySelector('.cp-gear [data-inspect]');
      if (!box) return;
      const result = await socket.command(managerName, 'player.world', { name: playerName });
      const d = result.ok ? result.data.inspect : null;
      if (d && d.name === u.name && !d.pending) {
        box.innerHTML = d.error ? escapeHtml(d.error) : `<div class="cp-kv">
          <span>Klan</span><span>${escapeHtml(d.clan || '—')}</span><span>Klan lideri</span><span>${escapeHtml(d.clanLeader || '—')}</span>
          <span>NP</span><span>${formatNumber(d.realmPoints)}</span><span>Ladder</span><span>${formatNumber(d.ladderPoints)}</span>
          <span>Rebirth</span><span>${d.rebirth}</span><span>Sıra</span><span>${d.rank}</span></div>`;
      } else if (tries < 10) setTimeout(() => fillInfo(tries + 1), 500);
      else box.textContent = 'Oyuncu bilgisi alınamadı';
    };
    if (!isKo1298()) setTimeout(fillInfo, 400);
    KO.alert(`${u.name} · Lv ${u.level}`, `<div class="cp-gear" data-owner="${escapeHtml(u.name)}">
        <div class="muted">${escapeHtml(u.clan || 'Klansız')} · ${escapeHtml(gd.races?.[u.race] || '')} ${escapeHtml(gd.classes?.[u.classId % 100] || '')} · ${escapeHtml(gd.nations?.[u.nation] || '')}</div>
        ${isKo1298() ? '' : '<fieldset><legend>Oyuncu bilgisi</legend><div data-inspect class="muted small">İsteniyor…</div></fieldset>'}
        <fieldset><legend>Görünen ekipman</legend><div class="ko-slots" style="--cols:4">${equipment.join('')}</div>
          <div class="muted small">Sunucu diğer oyuncuların yalnızca görünen ekipmanını gönderir.</div></fieldset>
        ${isKo1298() ? '' : `<fieldset><legend>Kostüm</legend><div class="ko-slots" style="--cols:5">${cosmetics.join('')}</div></fieldset>`}
      </div>`, { okText: 'Kapat' });
  }

  let chatKey = '';
  function renderChat() {
    const list = state.world?.chat || [];
    const key = list.length ? `${list.length}:${list[list.length - 1].at}` : '';
    if (key === chatKey) return;
    chatKey = key;
    const box = $('chatLog');
    const atBottom = box.scrollTop + box.clientHeight >= box.scrollHeight - 8;
    box.innerHTML = list.map((m) => `<div class="ch${m.channel}${m.channel === 34 ? ` n${m.nation}` : ''}">${m.sender ? `<b>${escapeHtml(m.sender)}</b>: ` : ''}${escapeHtml(m.text)}</div>`).join('');
    if (atBottom) box.scrollTop = box.scrollHeight;
  }

  // ------------------------------------------------------------ Ayarlar

  const RULE_BADGE = { sell: "Sat", delete: "Çöp", protect: "Koru", warehouse: "Banka" };
  const RULE_LABELS = { sell: "Satılacak (NPC)", delete: "Çöpe at (Sil)", protect: "Satıştan koru", warehouse: "Bankaya bırak", keep: "Envanterde tut" };
  state.itemRuleSet = null;
  state.itemRulesMap = new Map();
  state.itemNamesMap = new Map();
  state.ruleFilterTab = "all";

  function adoptItemRuleSet(set) {
    state.itemRuleSet = set || null;
    state.itemRulesMap = new Map();
    for (const r of set?.rules || []) state.itemRulesMap.set(Number(r.itemId), r);
  }

  async function loadItemRules() {
    try {
      const data = await api("GET", `/api/item-rules/live?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`);
      adoptItemRuleSet(data.set);
      renderItems();
      if (state.setTab === "loot") renderSettings();
    } catch { /* karakter oyunda olmayabilir */ }
  }

  async function setQuickItemRule(itemId, ruleOrNull, itemName = "") {
    itemId = Number(itemId);
    if (!itemId) return;
    if (itemName) state.itemNamesMap.set(itemId, itemName);
    try {
      if (!state.itemRuleSet) {
        const created = await api("POST", "/api/item-rules/sets", { manager: managerName, player: playerName });
        adoptItemRuleSet(created);
      }
      const url = `/api/item-rules/sets/${encodeURIComponent(state.itemRuleSet.id)}/items/${itemId}`;
      const updated = ruleOrNull
        ? await api("PUT", url, { pickup: !!ruleOrNull.pickup, disposition: ruleOrNull.disposition })
        : await api("DELETE", url);
      adoptItemRuleSet(updated);
      renderItems();
      if (state.setTab === "loot") renderSettings();
      const label = ruleOrNull ? (RULE_LABELS[ruleOrNull.disposition] || ruleOrNull.disposition) : "İşaret kaldırıldı";
      toast(`${itemName || ("#" + itemId)}: ${label}`);
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function loadSettings() {
    try {
      const data = await api('GET', `/api/automation?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`);
      state.settings = data.settings;
      loadItemRules();
      state.dirty = false;
      state.dirtySections.clear();
      renderSettings();
      renderOperation();
    } catch (err) {
      $('setBody').innerHTML = `<div class="muted">${escapeHtml(err.message)}</div>`;
    }
  }

  async function loadSkills(classId) {
    state.classId = classId;
    state.skillsProfile = activeProfile();
    const q = state.skillsProfile ? `?profile=${encodeURIComponent(state.skillsProfile)}` : '';
    try { state.skills = await api('GET', `/api/skills/class/${classId}${q}`); } catch { state.skills = []; }
    if (state.setTab === 'assistant') renderSettings();
  }

  const check = (path, label) => `<label><input type="checkbox" data-path="${path}" ${get(path) ? 'checked' : ''}> ${label}</label>`;
  // Sayısal alanlar boş kalmaz: kayıtta yoksa varsayılan (Manager profil varsayılanlarıyla aynı), o da yoksa alt sınır
  const NUMBER_DEFAULTS = {
    'assistant.hp.threshold': 50, 'assistant.mp.threshold': 30, 'assistant.attack.radius': 30, 'assistant.attack.skillIntervalMs': 300,
    'assistant.attack.avoidRadius': 8,
    'assistant.minor.threshold': 70, 'assistant.minor.intervalMs': 1500, 'assistant.rest.hpBelow': 40, 'assistant.rest.standAbove': 90,
    'assistant.party.healThreshold': 60, 'assistant.party.followDistance': 4, 'assistant.party.buffRefreshSeconds': 0,
    'loot.radius': 30, 'services.inventoryTrip.freeSlotsBelow': 2, 'services.repair.thresholdPercent': 20,
    'chat.repeat.intervalSeconds': 60, 'assistant.attack.basicIntervalMs': 0, 'assistant.rest.mpBelow': 30, 'assistant.rest.idleSeconds': 3,
    'loot.minPrice': 0, 'assistant.speedBooster.percent': 25, 'loot.reLootThreshold': 5,
  };
  const numberValue = (path, min) => {
    const value = get(path);
    if (value !== undefined && value !== null && value !== '') return value;
    return path in NUMBER_DEFAULTS ? NUMBER_DEFAULTS[path] : /\.minPrice$/.test(path) ? 0 : min;
  };
  const num = (path, label, min, max) => `<label>${label} <input type="number" data-path="${path}" data-num min="${min}" max="${max}" required value="${escapeHtml(numberValue(path, min))}"></label>`;
  const text = (path, label) => `<label class="stack">${label} <input data-path="${path}" value="${escapeHtml(get(path) ?? '')}"></label>`;
  const names = (path, label) => `<label class="stack">${label} <textarea data-path="${path}" data-list placeholder="Her satıra bir karakter adı">${escapeHtml((get(path) || []).join('\n'))}</textarea></label>`;
  const select = (path, label, options) => `<label>${label} <select data-path="${path}">${options.map(([v, t]) => `<option value="${v}" ${String(get(path)) === String(v) ? 'selected' : ''}>${t}</option>`).join('')}</select></label>`;

  // Sabit AoE noktası: sınıfın ilk açık yer skill'iyle
  function addPoint(x, z) {
    const rows = get('assistant.attack.points') || [];
    if (rows.length >= 16) return toast('En fazla 16 nokta', true);
    const ground = state.skills.filter((k) => [10, 11, 12, 16].includes(k.target) && k.type !== 4);
    const skill = ground.find(unlocked) || ground[0];
    if (!skill) return toast("Sınıfın yere atılan skill'i yok", true);
    set('assistant.attack.points', [...rows, { skillId: skill.id, x: Math.round(x * 10) / 10, z: Math.round(z * 10) / 10 }]);
    state.assistTab = 'attack';
    if (state.setTab === 'assistant') renderSettings();
    toast(`AoE noktası eklendi: ${fmt1(x)}, ${fmt1(z)} (kaydetmeyi unutmayın)`);
  }

  function markDirty(section) {
    state.dirtySections.add(section);
    state.dirty = true;
    $('saveInfo').textContent = 'Kaydedilmemiş değişiklik var';
  }

  function get(path) {
    return path.split('.').reduce((o, k) => (o == null ? o : o[k]), state.settings);
  }
  function set(path, value) {
    const keys = path.split('.');
    let o = state.settings;
    for (const k of keys.slice(0, -1)) o = o[k] ??= {};
    o[keys[keys.length - 1]] = value;
    markDirty(keys[0]);
    $('saveInfo').textContent = 'Kaydedilmemiş değişiklik var';
  }

  // Skill ağaçları (kimliğin yüzler basamağı). Temel sınıf: classId % 100 -> 1/5/6 savaşçı, 2/7/8 rogue, 3/9/10 büyücü, 4/11/12 rahip
  const TREE_NAMES = {
    warrior: { 5: 'Saldırı', 6: 'Savunma', 7: 'Berserker' },
    rogue: { 5: 'Okçuluk', 6: 'Suikast', 7: 'Keşif' },
    mage: { 5: 'Ateş', 6: 'Buz', 7: 'Şimşek' },
    priest: { 5: 'İyileştirme', 6: 'Kutsama', 7: 'Lanet' },
  };
  function treeName(tree) {
    const base = state.classId % 100;
    const group = [1, 5, 6].includes(base) ? 'warrior' : [2, 7, 8].includes(base) ? 'rogue'
      : [3, 9, 10].includes(base) ? 'mage' : [4, 11, 12].includes(base) ? 'priest' : '';
    if (tree === 0) return 'Temel';
    if (tree === 8) return 'Usta';
    return TREE_NAMES[group]?.[tree] || `Ağaç ${tree}`;
  }
  // Açık mı: ağaç skill'i o ağaca dağıtılmış puanla, temel skill karakter seviyesiyle açılır
  function unlocked(skill) {
    const w = state.player?.world || {};
    if (skill.tree >= 5 && skill.tree <= 8) return (w.skillPoints?.[skill.tree] ?? 0) >= skill.level;
    return (w.level ?? state.player?.info?.level ?? 0) >= skill.level;
  }

  const pickerTab = {};
  function skillPicker(path, filter) {
    const chosen = get(path) || [];
    const ids = chosen.map((b) => Number(b?.skillId ?? b)).filter((n) => Number.isFinite(n) && n > 0);
    const list = state.skills.filter(filter);
    if (!list.length) return '<div class="muted small">Skill listesi yükleniyor…</div>';
    const trees = [...new Set(list.map((s) => s.tree))].sort((a, b) => a - b);
    if (!trees.includes(pickerTab[path])) pickerTab[path] = trees[0];
    const tab = pickerTab[path];
    const selectedNames = ids.map((id) => state.skills.find((s) => s.id === id)?.name || `#${id}`);
    return `<div class="cp-picker">
      <div class="cp-tabs small" data-picker="${path}">${trees.map((t) => `<button type="button" data-tree="${t}" class="${t === tab ? 'active' : ''}">${escapeHtml(treeName(t))}
        <span class="muted">${list.filter((s) => s.tree === t && ids.includes(s.id)).length || ''}</span></button>`).join('')}</div>
      <div class="cp-skills" data-skills="${path}">${list.filter((s) => s.tree === tab).map((s) => {
        const order = ids.indexOf(s.id);
        const open = unlocked(s);
        // Manager'ın bildirdiği engel (silah türü, ok yok, MP); açılmamış skill '?' ile gösterilir
        const block = state.world?.skillBlocks?.[s.id] || (open ? '' : 'Açılmamış');
        return `<div class="cp-skill${order >= 0 ? ' on' : ''}${open ? '' : ' locked'}${block ? ' blocked' : ''}" data-skill="${s.id}" title="${escapeHtml(block || '')}">
          ${open ? KO.icons.skill(s.id, { size: 'xs' }) : '<span class="cp-unknown">?</span>'}
          <div>${escapeHtml(s.name)}<small>${block ? escapeHtml(block) : `${s.tree >= 5 ? `${s.level} puan` : `Lv ${s.level}`} · MP ${s.mp}${s.cast ? ` · ${s.cast} sn` : ''}`}</small></div>
          <span class="cp-order">${order >= 0 && !path.endsWith('buffs') ? order + 1 : ''}</span></div>`;
      }).join('')}</div>
      ${ids.length ? `<div class="muted small">Seçili${path.endsWith('buffs') ? '' : ' (sırayla)'}: ${selectedNames.map(escapeHtml).join(' → ')}</div>` : ''}
    </div>`;
  }

  // İksir seçimi: en küçük yeterli olan ya da envanterde tanınan belirli bir iksir
  function potionOptions(lane) {
    const list = state.world?.potions?.[lane] || state.player?.world?.potions?.[lane] || [];
    const options = [[0, 'En küçüğü kullan (otomatik)']];
    for (const p of list) options.push([p.id, `${p.name} · ${formatNumber(p.count)} adet${p.amount ? ` · +${formatNumber(p.amount)}` : ''}`]);
    const chosen = Number(get(`assistant.${lane}.itemId`) || 0);
    if (chosen && !list.some((p) => p.id === chosen)) options.push([chosen, `#${chosen} (envanterde yok)`]);
    return options;
  }

  // Hizmet NPC'si: "en yakın <tür>" (bulunulan haritada NpcPosition'dan karaktere en yakın) veya sabit kayıt
  const ROLE_TYPES = { repair: [1, 2], sell: [1, 2], supply: [4, 1, 2], bank: [3] };
  const currentZone = () => state.player?.world?.zone ?? 0;
  const here = () => state.player?.world?.position || [0, 0, 0];
  const typeName = (t) => state.gameData?.npcTypes?.[t] || `Tür ${t}`;
  const activeNpcPositions = () => (isKo1298() ? state.gameData?.npcPositions1298 : state.gameData?.npcPositions) || [];
  function npcOptions(role, npc) {
    const types = ROLE_TYPES[role];
    const rows = activeNpcPositions().filter((p) => p.zone === currentZone() && types.includes(p.type));
    const value = npc?.mode === 'fixed' ? `fixed:${npc.positionId}` : npc?.mode === 'ssid' ? 'ssid' : `nearest:${npc?.type || types[0]}`;
    const options = types.map((t) => [`nearest:${t}`, `En yakın ${typeName(t)} (otomatik)`]);
    for (const p of rows) options.push([`fixed:${p.id}`, `${p.name} · ${typeName(p.type)} · ${fmt1(Math.hypot(p.x - here()[0], p.z - here()[2]))} m`]);
    if (npc?.mode === 'ssid') options.push(['ssid', `Çevreden seçilen: ${npc.name || '#' + npc.ssid}`]);
    if (npc?.mode === 'fixed' && !rows.some((p) => p.id === npc.positionId)) options.push([value, `Kayıt #${npc.positionId} (başka harita)`]);
    return options.map(([v, t]) => `<option value="${escapeHtml(v)}" ${v === value ? 'selected' : ''}>${escapeHtml(t)}</option>`).join('');
  }
  function npcResolved(role, npc) {
    if (npc?.mode !== 'nearest') return '';
    const rows = activeNpcPositions().filter((p) => p.zone === currentZone() && p.type === npc.type);
    if (!rows.length) {
      return isKo1298()
        ? `Bu haritada kayıtlı 1298 ${escapeHtml(typeName(npc.type))} yok — kasabada yanından geçince otomatik öğrenilir veya Çevre → NPC'den seçilebilir`
        : `Bu haritada ${escapeHtml(typeName(npc.type))} kaydı yok (Data.db NpcPosition)`;
    }
    const best = rows.map((p) => ({ p, d: Math.hypot(p.x - here()[0], p.z - here()[2]) })).sort((a, b) => a.d - b.d)[0];
    return `Şu an en yakın: ${escapeHtml(best.p.name)} (${fmt1(best.d)} m)`;
  }

  function npcLabel(npc) {
    return npc ? `<span class="cp-npc">${escapeHtml(npc.name || `#${npc.ssid}`)} · bölge ${npc.zone} · ${fmt1(npc.x)}, ${fmt1(npc.z)}</span>` : '<span class="cp-npc">NPC seçilmedi (Çevre → NPC → Hizmet)</span>';
  }

  const DISPOSITIONS = [['keep', 'Sakla'], ['sell', 'Sat'], ['warehouse', 'Bankaya koy'], ['protect', 'Koru'], ['delete', 'Sil']];
  // byMagicOrRare değerleri (Item_Ext); adlar istemcideki renk gruplarına göre yaklaşık
  const RARITIES = [[0, 'Normal'], [1, 'Magic'], [2, 'Rare'], [3, 'Craft'], [4, 'Unique'], [5, 'Artılı'], [6, 'Set / Unique'], [11, 'Artılı (11)'], [12, 'Reverse']];

  const ASSIST_TABS = [['general', 'Genel'], ['potion', 'İksir'], ['buff', 'Buff'], ['party', 'Parti'], ['attack', 'Atak'], ['area', 'Alan']];
  // ------------------------------------------------------------ Yaratık filtresi (Savaş → Atak)
  // Liste yaratık türü kimliği (SSID, Data.db mob_us dwID) tutar; adlar /api/monsters ile alınır ve önbelleğe girer.
  const monsterNames = new Map(); // ssid -> ad (null: Data.db'de yok)
  let monsterSearch = { q: '', results: [], timer: 0 };
  function monsterName(id) {
    return monsterNames.get(id) || null;
  }
  async function loadMonsterNames(ids) {
    const missing = ids.filter((id) => !monsterNames.has(id));
    if (!missing.length) return;
    try {
      const data = await api('GET', `/api/monsters?ids=${missing.slice(0, 200).join(',')}`);
      for (const id of missing) monsterNames.set(id, data.names?.[id] ?? null);
      if (state.setTab === 'assistant' && state.assistTab === 'attack') renderSettings();
    } catch { /* adlar gelmezse kimlik gösterilir */ }
  }
  // Çevredeki yaratık türleri (ölü olmayan), aynı tür tek satır: en yakını
  function nearbyMonsterKinds() {
    const kinds = new Map();
    const pos = state.player?.world?.position || state.world?.position;
    for (const n of state.world?.npcList || []) {
      if (!n.monster || !n.ssid) continue;
      if (!monsterNames.has(n.ssid) && n.name) monsterNames.set(n.ssid, n.name);
      const d = pos && n.position ? Math.hypot(n.position[0] - pos[0], n.position[2] - pos[2]) : 0;
      const k = kinds.get(n.ssid);
      if (!k) kinds.set(n.ssid, { ssid: n.ssid, name: n.name || `#${n.ssid}`, level: n.level || 0, count: 1, d });
      else { k.count++; k.d = Math.min(k.d, d); }
    }
    return [...kinds.values()].sort((a, b) => a.d - b.d).slice(0, 24);
  }
  function monsterFilterHtml(monsters) {
    loadMonsterNames(monsters);
    const mode = get('assistant.attack.monsterFilter') || 'all';
    const listed = new Set(monsters);
    const hint = mode === 'allow' ? 'Yalnız listedeki yaratıklara saldırılır.'
      : mode === 'deny' ? 'Listedeki yaratıklara saldırılmaz, diğerlerine saldırılır.' : 'Tüm yaratıklara saldırılır; liste kullanılmaz.';
    const chip = (id) => `<span class="cp-chip" title="Tür kimliği ${id}">${escapeHtml(monsterName(id) || `#${id}`)}<em class="muted"> #${id}</em><button type="button" data-unfilter="${id}" title="Listeden çıkar">×</button></span>`;
    const near = nearbyMonsterKinds();
    const addBtn = (m) => `<button type="button" class="cp-btn cp-mon ${listed.has(m.ssid) ? 'on' : ''}" data-mon-toggle="${m.ssid}" title="Tür kimliği ${m.ssid}${m.d ? ` · ${fmt1(m.d)} m` : ''}">
      ${listed.has(m.ssid) ? '✓ ' : '+ '}${escapeHtml(m.name)}${m.level ? ` <em class="muted">Lv ${m.level}</em>` : ''}${m.count > 1 ? ` <em class="muted">×${m.count}</em>` : ''}</button>`;
    const results = monsterSearch.results.map((r) => `<button type="button" class="cp-btn cp-mon ${listed.has(r.id) ? 'on' : ''}" data-mon-toggle="${r.id}" title="Tür kimliği ${r.id}">
      ${listed.has(r.id) ? '✓ ' : '+ '}${escapeHtml(r.name)} <em class="muted">#${r.id}</em></button>`).join('');
    return `<fieldset class="cp-monfilter"><legend>Yaratık filtresi <span class="muted small">(${monsters.length} tür)</span></legend>
            <div class="cp-grid">${select('assistant.attack.monsterFilter', 'Saldırılacak yaratıklar', [['all', 'Hepsi'], ['allow', 'Yalnızca listedekiler'], ['deny', 'Listedekiler hariç']])}</div>
            <div class="muted small">${hint}</div>
            <div class="cp-chips">${monsters.map(chip).join('') || '<span class="muted small">Liste boş: aşağıdan çevredeki bir yaratığa ya da aramada bulduğuna tıklayın</span>'}</div>
            ${monsters.length ? '<div class="cp-row"><button type="button" class="cp-btn" data-mon-clear>Listeyi temizle</button></div>' : ''}
            <div class="cp-mon-sub">Çevredeki yaratıklar</div>
            <div class="cp-chips">${near.map(addBtn).join('') || '<span class="muted small">Çevrede yaratık görünmüyor</span>'}</div>
            <div class="cp-mon-sub">Data.db'de ara</div>
            <input class="cp-mon-search" data-mon-search type="search" placeholder="Yaratık adı (en az 2 harf), ör. Kecoon" value="${escapeHtml(monsterSearch.q)}" autocomplete="off">
            <div class="cp-chips" data-mon-results>${results || (monsterSearch.q.length >= 2 ? '<span class="muted small">Sonuç yok</span>' : '')}</div>
          </fieldset>`;
  }
  function toggleMonster(id) {
    const list = get('assistant.attack.monsterIds') || [];
    set('assistant.attack.monsterIds', list.includes(id) ? list.filter((v) => v !== id) : [...list, id]);
    const hit = monsterSearch.results.find((r) => r.id === id);
    if (hit) monsterNames.set(id, hit.name);
    const focused = document.activeElement?.matches?.('[data-mon-search]');
    renderSettings();
    renderNear(true);
    if (focused) $('setBody').querySelector('[data-mon-search]')?.focus();
  }
  // Arama: yazarken 300 ms bekleyip yalnız sonuç alanı yenilenir (kutu odağını kaybetmez)
  $('setBody').addEventListener('input', (e) => {
    const box = e.target.closest('[data-mon-search]');
    if (!box) return;
    monsterSearch.q = box.value.trim();
    clearTimeout(monsterSearch.timer);
    monsterSearch.timer = setTimeout(async () => {
      const q = monsterSearch.q;
      let results = [];
      if (q.length >= 2) {
        try {
          results = (await api('GET', `/api/monsters?q=${encodeURIComponent(q)}`)).results || [];
        } catch { /* sonuç yok sayılır */ }
      }
      if (q !== monsterSearch.q) return; // bu arada yeni harf yazıldı
      monsterSearch.results = results;
      const listed = new Set(get('assistant.attack.monsterIds') || []);
      const target = $('setBody').querySelector('[data-mon-results]');
      if (!target) return;
      target.innerHTML = results.map((r) => `<button type="button" class="cp-btn cp-mon ${listed.has(r.id) ? 'on' : ''}" data-mon-toggle="${r.id}" title="Tür kimliği ${r.id}">
        ${listed.has(r.id) ? '✓ ' : '+ '}${escapeHtml(r.name)} <em class="muted">#${r.id}</em></button>`).join('')
        || (q.length >= 2 ? '<span class="muted small">Sonuç yok</span>' : '');
    }, 300);
  });

  function renderSettings() {
    const s = state.settings;
    if (!s) return;
    let html = '';
    switch (state.setTab) {
      case 'assistant': {
        const monsters = s.assistant.attack.monsterIds || [];
        // Savaş ayarları türüne göre alt sekmelerde; değişiklikler sekmeler arasında korunur (tek 'assistant' bölümü)
        const sub = ASSIST_TABS.some(([k]) => k === state.assistTab) ? state.assistTab : 'general';
        const tabs = `<div class="cp-tabs small cp-subtabs">${ASSIST_TABS.map(([k, label]) =>
          `<button type="button" data-subtab="${k}" class="${k === sub ? 'active' : ''}">${label}</button>`).join('')}</div>`;
        // Buff: hedefi kendi ya da parti olan 4. tür skill'ler (partiye atılabilen buff kendine de atılır)
        const buffSkill = (k) => k.type === 4 && !k.emote && [1, 2, 3, 4, 6, 36].includes(k.target);
        // Kendine: buff'lar ve kendine / dosta atılan iyileştirme (3. tür) skill'leri
        const selfSkill = (k) => buffSkill(k) || ((k.type === 3 || k.type === 5) && [1, 2, 3, 4, 36].includes(k.target));
        const groundSkill = (k) => [10, 11, 12, 16].includes(k.target) && k.type !== 4;
        const healRows = () => {
          const rows = s.assistant.party.healMembers || [];
          const party = (state.player?.world?.party || []).map((m) => m.name).filter((n) => n && !rows.some((r) => r.name === n));
          return `<table class="cp-list"><tr><td>Üye</td><td>HP % altında</td><td></td></tr>
            ${rows.map((r, i) => `<tr><td><input data-path="assistant.party.healMembers.${i}.name" value="${escapeHtml(r.name || '')}" style="width:140px"></td>
              <td><input type="number" data-path="assistant.party.healMembers.${i}.threshold" data-num min="1" max="99" value="${r.threshold ?? 60}" style="width:60px"></td>
              <td><button class="cp-btn" data-heal-del="${i}">×</button></td></tr>`).join('')}</table>
            <div class="cp-actions"><button class="cp-btn" data-heal-add="">Üye ekle</button>
              ${party.map((n) => `<button class="cp-btn" data-heal-add="${escapeHtml(n)}">+ ${escapeHtml(n)}</button>`).join('')}</div>`;
        };
        const pointRows = () => {
          const rows = s.assistant.attack.points || [];
          const options = state.skills.filter(groundSkill);
          if (!options.length) return '<div class="muted small">Sınıfın yere atılan skill\'i yok</div>';
          return `${rows.length ? `<table class="cp-list"><tr><td>Skill</td><td>X</td><td>Z</td><td></td></tr>
            ${rows.map((p, i) => `<tr><td><select data-path="assistant.attack.points.${i}.skillId">${options.map((k) =>
                `<option value="${k.id}" ${k.id === p.skillId ? 'selected' : ''}>${escapeHtml(k.name)}${unlocked(k) ? '' : ' (açılmamış)'}</option>`).join('')}</select></td>
              <td><input type="number" data-path="assistant.attack.points.${i}.x" data-num min="0" max="6553" step="0.1" value="${fmt1(p.x)}" style="width:80px"></td>
              <td><input type="number" data-path="assistant.attack.points.${i}.z" data-num min="0" max="6553" step="0.1" value="${fmt1(p.z)}" style="width:80px"></td>
              <td><button class="cp-btn" data-point-del="${i}">×</button></td></tr>`).join('')}</table>` : ''}
            <div class="cp-actions"><button class="cp-btn" data-point-add="here">Şimdiki konuma nokta</button>
              <button class="cp-btn" data-point-add="map">${state.pickPoint ? 'Haritada bir noktaya tıklayın…' : 'Haritadan nokta seç'}</button></div>`;
        };
        const selfRows = () => {
          const rows = s.assistant.buffs || [];
          if (!rows.length) return '';
          return `<table class="cp-list cp-self-rows"><tr><td>Skill</td><td>Ne zaman</td><td>Eşik %</td><td>Aralık (sn)</td></tr>
            ${rows.map((b, i) => `<tr><td>${escapeHtml(state.skills.find((k) => k.id === b.skillId)?.name || `#${b.skillId}`)}</td>
              <td><select data-path="assistant.buffs.${i}.mode">${[['buff', 'Buff bitince'], ['hp', 'HP eşiğin altında'], ['mp', 'MP eşiğin altında'], ['interval', 'Belirli aralıkla']]
                .map(([v, t]) => `<option value="${v}" ${(b.mode || 'buff') === v ? 'selected' : ''}>${t}</option>`).join('')}</select></td>
              <td><input type="number" data-path="assistant.buffs.${i}.threshold" data-num min="1" max="100" value="${b.threshold ?? 50}" style="width:60px"></td>
              <td><input type="number" data-path="assistant.buffs.${i}.intervalSeconds" data-num min="1" max="3600" value="${b.intervalSeconds ?? 60}" style="width:70px"></td></tr>`).join('')}</table>`;
        };
        const partyBuff = (k) => k.type === 4 && !k.emote && [2, 3, 4, 6, 36].includes(k.target);
        let body = '';
        if (sub === 'general') body = `
          <fieldset><legend>Genel</legend>
            <div class="cp-grid">${check('assistant.enabled', 'Aktif (iksir, buff, parti, iyileştirme, oto kutu)')}${check('assistant.autoStart', 'Oyuna girince botu başlat')}</div>
            <div class="muted small">Aktif / Pasif destek işlerini, Botu başlat / Durdur yalnız saldırıyı yönetir.</div>
          </fieldset>
          <fieldset><legend>Ölüm</legend>
            <div class="cp-grid">${check('assistant.death.respawn', 'Ölünce yeniden doğ')}${check('assistant.death.returnToFarm', 'Ölünce farma dön')}
            ${check('assistant.death.chat', 'Dirildikten sonra blink geçince partiye yaz')}</div>
            ${text('assistant.death.chatText', 'Ölüm sonrası parti mesajı')}
            <div class="muted small">Mesajdan 2 sn sonra farma dönülür. Varsayılan mesaj: 444</div>
          </fieldset>
          <fieldset${isKo1298() ? ' hidden' : ''}><legend>Genie</legend>
            <div class="cp-grid">${check('assistant.useGenie', 'Genie ile avla')}</div>
            <div class="muted small">Asistan başlayınca Genie başlatılır, puan bitince envanterdeki şarj eşyası kullanılır; iksir ve saldırı Genie'nindir.
              Asistan ölümü, yeniden doğmayı ve farma dönüşü yönetir. ${escapeHtml(state.player?.world?.genie?.status || '')}</div>
          </fieldset>
          <fieldset><legend>Hız</legend>
            <div class="cp-grid">${check('assistant.speedBooster.enabled', 'Speed booster')}${num('assistant.speedBooster.percent', 'Ek hız (%)', 0, 100)}</div>
            <div class="muted small">Swift / Sprint / Light Feet hız buff'ları otomatik uygulanır; Speed booster bunun üzerine eklenir (asistan kapalıyken de geçerli).</div>
          </fieldset>
          <fieldset><legend>Otomatik Eşya Giyme</legend>
            <div class="cp-grid">${check('assistant.autoEquip.enabled', 'Daha iyi eşyaları otomatik giy')}${check('assistant.autoEquip.armor', 'Zırh ve takılar')}
            ${check('assistant.autoEquip.weapons', 'Silahlar')}${check('assistant.autoEquip.sameWeaponType', 'Yalnızca aynı silah türü (1H/2H koru)')}</div>
            <div class="muted small">Farm sırasında düşen daha iyi eşyaları ırk, sınıf/job ve temel (base) stat kurallarına göre otomatik giyer.</div>
          </fieldset>`;
        else if (sub === 'potion') body = `
          <fieldset><legend>HP iksiri</legend>
            <div class="cp-grid">${check('assistant.hp.enabled', 'HP iksiri')}${num('assistant.hp.threshold', 'HP %', 1, 99)}</div>
            ${select('assistant.hp.itemId', 'Kullanılacak', potionOptions('hp'))}
          </fieldset>
          <fieldset><legend>MP iksiri</legend>
            <div class="cp-grid">${check('assistant.mp.enabled', 'MP iksiri')}${num('assistant.mp.threshold', 'MP %', 1, 99)}</div>
            ${select('assistant.mp.itemId', 'Kullanılacak', potionOptions('mp'))}
          </fieldset>
          <fieldset><legend>Minor</legend>
            <div class="cp-grid">${check('assistant.minor.enabled', 'Minor (rogue)')}${num('assistant.minor.threshold', 'HP % altında', 1, 99)}</div>
          </fieldset>
          <fieldset><legend>Oturma ve dinlenme</legend>
            <div class="cp-grid">${check('assistant.rest.idle', 'Boştayken otomatik otur')}${num('assistant.rest.idleSeconds', 'Hareketsiz bekleme (sn)', 0, 3600)}</div>
            <div class="cp-grid">${check('assistant.rest.enabled', 'HP iksiri yokken otur')}${num('assistant.rest.hpBelow', 'HP % altında', 1, 99)}
            ${check('assistant.rest.mp', 'MP iksiri yokken otur')}${num('assistant.rest.mpBelow', 'MP % altında', 1, 99)}
            ${num('assistant.rest.standAbove', 'HP ve MP % olunca kalk', 2, 100)}</div>
            <div class="muted small">Yapılacak iş (hedef, buff, parti) çıkınca karakter kalkar.</div>
          </fieldset>`;
        else if (sub === 'buff') body = `
          <fieldset><legend>Kendine</legend>
            <div class="muted small">Partiye atılabilen buff'lar da burada; kendine atılır. İyileştirme ve MP skill'leri de seçilebilir.</div>
            <div class="cp-actions" style="margin-bottom:6px"><button type="button" class="cp-btn" data-autofill="buffs">⚡ Açık kendi bufflarını doldur</button></div>
            ${skillPicker('assistant.buffs', selfSkill)}
            ${selfRows()}
          </fieldset>
          <fieldset><legend>Partiye</legend>
            <div class="cp-grid">${num('assistant.party.buffRefreshSeconds', 'Yenileme (sn, 0: skill süresi)', 0, 3600)}</div>
            <div class="muted small">Parti üyelerine (ve kendine) sırayla atılır.</div>
            <div class="cp-actions" style="margin-bottom:6px"><button type="button" class="cp-btn" data-autofill="partyBuffs">⚡ Açık parti bufflarını doldur</button></div>
            ${skillPicker('assistant.party.buffs', partyBuff)}
          </fieldset>`;
        else if (sub === 'party') body = `
          <fieldset><legend>İyileştirme</legend>
            <div class="cp-grid">${check('assistant.party.heal', 'Üyeleri iyileştir')}${num('assistant.party.healThreshold', 'HP % altında', 1, 99)}
            ${check('assistant.party.groupHeal', 'Grup Heal (2+ kişi eşik altında)')}${check('assistant.party.emergencyHeal', 'Acil Complete Heal (<%35)')}</div>
            <div class="muted small">MP yetersizse alt kademe heal'e otomatik düşülür. Üyeye özel eşik (listede olmayanlar yukarıdaki eşiği kullanır):</div>
            <div class="cp-actions" style="margin:6px 0"><button type="button" class="cp-btn" data-autofill="partyHeal">⚡ En güçlü Heal / Grup Heal / Cure seç</button></div>
            ${healRows()}
          </fieldset>
          <fieldset><legend>Cure</legend>
            <div class="cp-grid">${check('assistant.party.cure', 'Zehir / hastalık / laneti temizle (kendine ve partiye)')}
            ${check('assistant.party.partyCure', 'Parti Cure / Bless of God (2+ kişi)')}</div>
            <div class="muted small">Sınıfın Cure Disease / Cure Curse / Bless of God skill'i, etki sunucudan bildirilince atılır.</div>
          </fieldset>
          <fieldset><legend>Lider</legend>
            <div class="cp-grid">${check('assistant.party.follow', 'Lideri takip et')}${num('assistant.party.followDistance', 'Takip mesafesi (m)', 1, 30)}
            ${check('assistant.party.followSpread', 'Dağınık takip (doğal konumlanma)')}${check('assistant.party.assist', 'Liderin hedefine saldır')}</div>
            <div class="muted small">Dağınık takip: liderin arkasında üst üste binmek yerine etrafında doğal mesafede yürür.</div>
          </fieldset>`;
        else if (sub === 'attack') body = `
          <fieldset><legend>Saldırı</legend>
            <div class="cp-grid">${check('assistant.attack.enabled', 'Saldır')}${check('assistant.attack.basicAttack', 'Normal vuruş')}
            ${check('assistant.attack.approach', 'Hedefe yaklaş')}${check('assistant.attack.avoidSteal', 'Başkasının vurduğu yaratığa saldırma (KS)')}
            ${num('assistant.attack.skillIntervalMs', 'Skill arası (ms)', 0, 10000)}
            ${num('assistant.attack.basicIntervalMs', 'Normal vuruş aralığı (ms, 0: silah hızı)', 0, 60000)}
            ${select('assistant.attack.order', 'Skill sırası', [['configured', 'Listedeki ilk hazır'], ['round-robin', 'Sırayla'], ['longest-cooldown', 'En uzun bekleyen'], ['random', 'Rastgele']])}
            ${select('assistant.attack.selectionMode', 'Hedef seçimi', [['automatic', 'Otomatik (en yakın)'], ['manual', 'El ile seçilen'], ['leader', 'Liderin hedefi']])}</div>
          </fieldset>
          ${monsterFilterHtml(monsters)}
          <fieldset><legend>Taktik</legend>
            <div class="cp-grid">${check('assistant.attack.ksMode', 'KS modu')}${check('assistant.attack.kite', 'Kite (skill beklerken uzaklaş)')}
            ${check('assistant.attack.reposition', 'Yaratık grubunun ortasına yaklaş')}${check('assistant.attack.spawnAoe', 'Doğuş noktasına AoE')}
            ${check('assistant.attack.combo35', "Okçu 3'lü/5'li kombo")}
            ${select('assistant.attack.aoeMode', 'AoE hedefleme', [['target', 'Seçili hedef'], ['cluster', 'Dinamik küme (Cluster)']])}
            ${num('assistant.attack.aoeMinMobs', 'Küme min. yaratık', 1, 30)}
            ${check('assistant.attack.pvpEnabled', 'Otomatik PvP (Karşı Irk)')}
            ${select('assistant.attack.pvpPriority', 'PvP önceliği', [['pvp_first', 'Önce PvP'], ['nearest', 'En yakın (Mob + PvP)'], ['pvp_only', 'Yalnızca PvP']])}</div>
            <div class="muted small">KS modu: skill arası beklenmez, kutular savaş bitince toplanır. Kite ve grup yaklaşımı farm alanı içinde çalışır.
              Doğuş AoE'si: farm alanında doğuş süresi iki kez düzenli ölçülen yaratığın doğacağı yere, listedeki ilk yer skill'i büyü süresi kadar önce atılır.</div>
          </fieldset>
          <fieldset><legend>Atak skill'leri</legend>
            <div class="cp-actions" style="margin-bottom:6px"><button type="button" class="cp-btn" data-autofill="attack">⚡ Açık en güçlü atak skillerini doldur</button></div>
            ${skillPicker('assistant.attack.skillIds', (k) => k.target === 7 || groundSkill(k))}</fieldset>
          <fieldset><legend>Otomatik skill senkronizasyonu (level / puan değişince)</legend>
            <div class="cp-grid">${check('assistant.autoSkills.enabled', 'Açılan skilleri otomatik sıraya al')}
            ${check('assistant.autoSkills.attack', 'Atak')}${check('assistant.autoSkills.includeAoe', 'AoE dahil')}
            ${check('assistant.autoSkills.debuff', 'DB (Debuff)')}${check('assistant.autoSkills.buffs', 'Kendi Buff')}
            ${check('assistant.autoSkills.party', 'Parti Heal/Buff/Cure')}
            ${num('assistant.autoSkills.maxAttack', 'Max atak skill', 1, 12)}
            ${select('assistant.autoSkills.mode', 'Güncelleme modu', [['replace', 'Listeyi yenile'], ['prepend', 'Başa ekle']])}</div>
            <div class="muted small">Karakter seviye atladığında, sınıf yükselttiğinde veya yeni skill puanı verdiğinde puanı yeten en güçlü skiller otomatik olarak listeye alınır.</div>
          </fieldset>
          <fieldset><legend>Debuff skill'leri (DB Priest)</legend>
            <div class="cp-actions" style="margin-bottom:6px"><button type="button" class="cp-btn" data-autofill="debuff">⚡ Açık DB skillerini doldur</button></div>
            ${skillPicker('assistant.attack.debuffSkillIds', (k) => k.type === 4 && (k.target === 7 || [10, 11, 12, 16].includes(k.target)))}
            <div class="muted small">Hedef bazlı takip edilir: tuttuysa süresi boyunca tekrar atılmaz, resist olursa 3 sn sonra yeniden denenir.</div>
          </fieldset>
          <fieldset><legend>Sabit noktaya AoE</legend>
            <div class="muted small">Skill hazır olunca, noktanın 8 m yakınında saldırılabilir yaratık varsa noktaya atılır.</div>
            ${pointRows()}
          </fieldset>`;
        else if (sub === 'area') body = `
          <fieldset><legend>Farm alanı</legend>
            <div class="cp-grid">${check('assistant.attack.returnToCenter', 'Hedef yokken merkeze dön')}${num('assistant.attack.radius', 'Arama yarıçapı (m)', 3, 150)}</div>
            ${s.assistant.attack.rect ? `<div class="cp-row"><span class="muted small">Avlanma alanı (dikdörtgen): ${fmt1(s.assistant.attack.rect[0])}, ${fmt1(s.assistant.attack.rect[1])} → ${fmt1(s.assistant.attack.rect[2])}, ${fmt1(s.assistant.attack.rect[3])}</span>
                <button class="cp-btn" data-center="rect-clear">Daireye dön</button></div>`
              : `<div class="cp-row"><span class="muted small">Farm merkezi: ${s.assistant.attack.center ? `${fmt1(s.assistant.attack.center[0])}, ${fmt1(s.assistant.attack.center[1])}` : 'asistanın başladığı yer'} · yarıçap ${fmt1(s.assistant.attack.radius)} m</span>
              <button class="cp-btn" data-center="set">Merkezi şimdiki konum yap</button>
              ${s.assistant.attack.center ? '<button class="cp-btn" data-center="clear">Merkezi kaldır</button>' : ''}</div>`}
            <div class="cp-row"><span class="muted small">Dikdörtgen alan: iki köşeye gidip sırayla işaretle (ya da haritada Ctrl + sürükle)</span>
              <button class="cp-btn" data-center="corner1">1. köşe: şimdiki konum${state.rectCorner ? ` (${fmt1(state.rectCorner[0])}, ${fmt1(state.rectCorner[1])})` : ''}</button>
              <button class="cp-btn" data-center="corner2" ${state.rectCorner ? '' : 'disabled'}>2. köşe: şimdiki konum</button></div>
          </fieldset>
          <fieldset><legend>Yasak bölgeler</legend>
            <div class="cp-row"><span class="muted small">İçindeki yaratıklara saldırılmaz:</span>
              <button class="cp-btn" data-center="avoid">Şimdiki konum (${fmt1(numberValue('assistant.attack.avoidRadius', 1) || 8)} m)</button>${num('assistant.attack.avoidRadius', 'Yarıçap', 1, 100)}</div>
            <div class="cp-chips">${(s.assistant.attack.avoid || []).map((z, i) => `<span class="cp-chip">${fmt1(z.x)}, ${fmt1(z.z)} · ${fmt1(z.radius)} m<button data-unavoid="${i}">×</button></span>`).join('') || '<span class="muted small">Yasak bölge yok</span>'}</div>
          </fieldset>
          </fieldset>`;
        html = tabs + body;
        break;
      }
      case 'loot': {
        const filters = s.loot.filters || [];
        html = `<fieldset><legend>Toplama</legend>
            <div class="cp-grid">${check('loot.enabled', 'Loot topla')}${check('loot.coins', 'Noah topla')}
            ${check('loot.pickupAll', 'Hiçbir kurala uymayanları da topla')}${num('loot.radius', 'Yarıçap (m)', 3, 100)}
            ${check('loot.farmAreaOnly', 'Yalnız farm alanındaki kutular (asistan çalışırken)')}</div>
          </fieldset>
          <fieldset><legend>İşaretli Eşyalar (Satılacaklar / Çöpe Atılacaklar / Korunanlar)</legend>
            ${(() => {
              const allRules = [...(state.itemRuleSet?.rules || [])];
              const tab = state.ruleFilterTab || "all";
              const counts = { all: allRules.length, sell: 0, delete: 0, protect: 0, warehouse: 0 };
              for (const r of allRules) if (r.disposition in counts) counts[r.disposition]++;
              const shown = tab === "all" ? allRules : allRules.filter((r) => r.disposition === tab);
              const tabsHtml = [["all", "Hepsi"], ["sell", "Satılacak"], ["delete", "Çöpe at"], ["protect", "Korunan"], ["warehouse", "Banka"]]
                .map(([k, lbl]) => `<button type="button" class="cp-btn cp-mini${tab === k ? " primary" : ""}" data-rule-tab="${k}">${lbl} (${counts[k] || 0})</button>`).join(" ");
              const rowsHtml = shown.length ? `<table class="cp-list" style="margin-top:6px"><tr><td>Eşya</td><td>Topla</td><td>İşlem</td><td></td></tr>`
                + shown.map((r) => {
                  const id = Number(r.itemId);
                  const name = state.itemNamesMap.get(id) || `#${id}`;
                  return `<tr><td style="display:flex;align-items:center;gap:6px">${KO.icons.item(id, { size: "xs" })}<span>${escapeHtml(name)} <span class="muted small">#${id}</span></span></td>
                    <td><input type="checkbox" data-qrule-pickup="${id}" ${r.pickup ? "checked" : ""}></td>
                    <td><select data-qrule-disp="${id}">${Object.entries(RULE_LABELS).map(([v, t]) => `<option value="${v}" ${r.disposition === v ? "selected" : ""}>${escapeHtml(t)}</option>`).join("")}</select></td>
                    <td><button type="button" class="cp-btn cp-mini" data-qrule-del="${id}" title="Listeden çıkar">×</button></td></tr>`;
                }).join("") + `</table>`
                : `<div class="muted small" style="margin-top:6px">Bu kategoride işaretli eşya yok. Envanterde bir eşyaya tıklayıp tek tıkla <strong>Satılacak</strong> veya <strong>Çöpe atılacak</strong> olarak işaretleyebilirsin.</div>`;
              return `<div class="cp-actions" style="gap:4px;flex-wrap:wrap">${tabsHtml}</div>${rowsHtml}
                <div class="cp-row" style="margin-top:8px;gap:6px">
                  <input type="number" id="qRuleAddId" placeholder="Eşya ID (ör: 120110000)" style="width:170px">
                  <select id="qRuleAddDisp"><option value="sell">Satılacak (NPC)</option><option value="delete">Çöpe at (Sil)</option><option value="protect">Satıştan koru</option><option value="warehouse">Bankaya bırak</option></select>
                  <button type="button" class="cp-btn" data-qrule-add="1">+ Listeye Ekle</button>
                </div>
                <div class="muted small" style="margin-top:4px">Karakter bazlı kaydedilir ve Manager'a anında uygulanır (Kaydet'e basmana gerek yok).</div>`;
            })()}
          </fieldset>
          <fieldset><legend>Parti ve Re-Loot</legend>
            <div class="cp-grid">${check('loot.partySync', 'Parti loot senkronu')}${check('loot.reLoot', 'Re-Loot eşiği')}
            ${num('loot.reLootThreshold', 'Toplanamayan kutu bundan fazlaysa', 1, 1000)}</div>
            <div class="muted small">Senkron: gidilen kutu parti sohbetinde duyurulur, başka üyenin gittiği kutuya gidilmez (üyelerde de açık olmalı).
              Re-Loot: denemesi tükenmiş kutu sayısı eşiği aşınca kutular yeniden denenir.</div>
            <div class="cp-actions"><button class="cp-btn" data-tool="loot.reloot">Şimdi Re-Loot</button></div>
          </fieldset>
          <fieldset><legend>Genel koşullar</legend>
            <div class="cp-grid">${check('loot.stackable', 'Tüm sayılabilir eşyaları topla')}${check('loot.unique', 'Unique eşyaları topla')}
            ${select('loot.minUpgrade', 'Eşya + seviyesi', [[0, 'Kapalı'], ...[1, 2, 3, 4, 5, 6, 7, 8, 9, 10].map((n) => [n, `+${n} ve üstünü topla`])])}
            ${num('loot.minPrice', 'En az NPC satış fiyatı (premiumsuz, 0: kapalı)', 0, 2100000000)}</div>
            <div class="muted small">Öncelik: eşya başına kural → sayılabilir → fiyat sınırı (altındakiler toplanmaz) → unique → + seviyesi → filtreler (sırayla) → "uymayanları da topla".</div>
          </fieldset>
          ${filters.map((f, i) => `<fieldset><legend>Filtre ${i + 1}${f.name ? ` · ${escapeHtml(f.name)}` : ''}</legend>
            <div class="cp-grid">${check(`loot.filters.${i}.enabled`, 'Açık')}${text(`loot.filters.${i}.name`, 'Ad')}
            ${select(`loot.filters.${i}.pickup`, 'Eşleşince', [['true', 'Topla'], ['false', 'Toplama']])}
            ${select(`loot.filters.${i}.disposition`, 'Sonra', DISPOSITIONS)}
            ${select(`loot.filters.${i}.minUpgrade`, 'Artı', [[0, 'Hepsi'], ...[1, 2, 3, 4, 5, 6, 7, 8, 9, 10].map((n) => [n, `+${n} ve üstü`])])}
            ${num(`loot.filters.${i}.minPrice`, 'En az satış fiyatı', 0, 2100000000)}</div>
            ${text(`loot.filters.${i}.nameContains`, 'Adında geçen')}
            <label class="stack">Sabit eşya listesi (kimlikler, virgülle; boş: hepsi)
              <input data-path="loot.filters.${i}.itemIds" data-ids value="${escapeHtml((f.itemIds || []).join(', '))}"></label>
            <div class="cp-chips">${RARITIES.map(([v, label]) => `<label class="cp-chip"><input type="checkbox" data-rarity="${i}" value="${v}" ${(f.rarities || []).includes(v) ? 'checked' : ''}> ${label}</label>`).join('')}
              <span class="muted small">(nadirlik; hiçbiri seçilmezse hepsi)</span></div>
            <div class="cp-actions"><button class="cp-btn" data-filter-up="${i}" ${i ? '' : 'disabled'}>Yukarı</button>
              <button class="cp-btn" data-filter-del="${i}">Sil</button></div>
          </fieldset>`).join('')}
          <button class="cp-btn" id="btnFilterAdd">Filtre ekle</button>`;
        break;
      }
      case 'services': {
        if (isKo1298() && Date.now() - (state._gdRefreshAt || 0) > 4000) {
          state._gdRefreshAt = Date.now();
          api('GET', '/api/game-data').then((gd) => {
            if (gd && JSON.stringify(gd.npcPositions1298 || []) !== JSON.stringify(state.gameData?.npcPositions1298 || [])) {
              state.gameData = gd;
              renderSettings();
            }
          }).catch(() => {});
        }
        const items = s.services.supply.items || [];
        html = `<fieldset><legend>Genel</legend>
            <div class="cp-grid">${check('services.enabled', 'Hizmetler açık')}${num('services.inventoryTrip.freeSlotsBelow', 'Boş yer bundan azsa', 1, 28)}</div>
          </fieldset>
          <fieldset><legend>Yolculuk</legend>
            <div class="cp-grid">${check('services.travel.townBefore', 'Gitmeden önce Town at')}${check('services.travel.chatBeforeReturn', 'Farma dönmeden önce partiye yaz')}</div>
            ${text('services.travel.chatText', 'Dönüş mesajı')}
            <div class="muted small">Town onayından 2 sn sonra NPC'ye yürünür. Mesaj partideyken gönderilir, 2 sn sonra dönülür.</div>
          </fieldset>
          ${['repair', 'sell', 'supply', 'bank'].map((role) => `<fieldset><legend>${{ repair: 'Tamir', sell: 'Satış', supply: 'İkmal', bank: 'Banka' }[role]}</legend>
            <div class="cp-row">${check(`services.${role}.enabled`, 'Açık')}
              <select data-npc-role="${role}">${npcOptions(role, s.services[role].npc)}</select>
              <button class="cp-btn" data-run="${role}">Şimdi çalıştır</button></div>
            <div class="muted small">${npcResolved(role, s.services[role].npc)}</div>
            ${role === 'repair' ? `<div class="cp-grid">${num('services.repair.thresholdPercent', 'Dayanıklılık % altına inince', 0, 99)}
              ${check('services.repair.supplyOnVisit', "RPR'ye gidince pot da al")}${check('services.repair.includeInventory', 'Çantadaki eşyaları da tamir et')}</div>` : ''}
            ${role === 'sell' ? `<div class="cp-grid">${check('services.sell.allExceptProtected', 'Korunanlar dışındaki her şeyi sat')}</div>
              <div class="muted small">Korunan (protect) kurallı eşyalar, banka açıkken bankaya gidecekler ve ikmal ürünleri satılmaz.</div>` : ''}
            ${role === 'supply' ? `<div class="cp-grid">${check('services.supply.repairOnVisit', 'Pot almaya gidince RPR de yap')}</div>` : ''}
            ${role === 'supply' ? `<table class="cp-list"><tr><td>Eşya kimliği</td><td>En az</td><td>Hedef</td><td></td></tr>
              ${items.map((it, i) => `<tr>${['itemId', 'minCount', 'targetCount'].map((k) => `<td><input type="number" data-supply="${i}" data-key="${k}" value="${it[k] ?? 0}" style="width:${k === 'itemId' ? 110 : 60}px"></td>`).join('')}
                <td><button class="cp-btn" data-supply-del="${i}">×</button></td></tr>`).join('')}</table>
              <button class="cp-btn" id="btnSupplyAdd">Ürün ekle</button>
              <div class="muted small">Ürünün dükkandaki yeri Data.db dükkan listesinden (itemsell_table) bulunur.</div>` : ''}
          </fieldset>`).join('')}`;
        break;
      }
      case 'requests':
        html = `<fieldset><legend>Parti</legend>
            ${check('requests.party.autoAccept', 'Listedekilerin davetini kabul et')}${check('requests.party.declineOthers', 'Diğer davetleri reddet')}
            ${check('requests.party.acceptManager', "Manager'ımdaki karakterlerin davetini kabul et")}
            ${check('requests.party.acceptFriends', 'Arkadaşlarımın davetini kabul et')}${check('requests.party.inviteFriends', 'Çevrimiçi arkadaşları partiye davet et')}
            <div class="muted small">Arkadaşlar (${(state.player?.world?.friends || []).length}): ${(state.player?.world?.friends || []).map((f) =>
              `${escapeHtml(f.name)}${f.online ? ' ●' : ''}${f.inParty ? ' (partide)' : ''}`).join(', ') || 'liste gelmedi'}
              <button class="cp-btn cp-mini" data-tool="friends.refresh">Yenile</button></div>
            ${names('requests.party.allowedNames', 'İzinli adlar')}
            ${check('requests.party.invite', 'Listedeki oyuncuları partiye davet et')}
            ${names('requests.party.inviteNames', 'Davet edilecek adlar')}
            <div class="muted small">Davet: lider ya da partisizken, aynı ulustan görünen oyunculara, ad başına 30 sn'de bir.</div></fieldset>
          <fieldset><legend>Takas</legend>
            ${check('requests.trade.autoAccept', 'Listedekilerin isteğini kabul et')}${check('requests.trade.autoDecline', 'Diğer istekleri reddet')}
            ${names('requests.trade.allowedNames', 'İzinli adlar')}</fieldset>
          <fieldset><legend>Arena</legend>${check('requests.arena.block', 'Arena davetlerini reddet')}</fieldset>`;
        break;
      case 'chat':
        html = `<fieldset><legend>Tekrarlanan mesaj</legend>
            <div class="cp-grid">${check('chat.repeat.enabled', 'Açık')}${select('chat.repeat.channel', 'Kanal', [[1, 'Genel'], [3, 'Parti'], [5, 'Bağır'], [6, 'Klan']])}
            ${num('chat.repeat.intervalSeconds', 'Aralık (sn)', 1, 3600)}</div>
            ${text('chat.repeat.text', 'Mesaj')}</fieldset>
          <fieldset><legend>Chat komutları (parti sohbeti)</legend>
            <div class="cp-grid">${check('chat.commands.respondBuff', 'HP buff isteğine yanıt')}${text('chat.commands.buffText', 'HP buff metni')}
            ${check('chat.commands.respondAc', 'AC isteğine yanıt')}${text('chat.commands.acText', 'AC metni')}
            ${check('chat.commands.respondResist', 'Direnç isteğine yanıt')}${text('chat.commands.resistText', 'Direnç metni')}
            ${check('chat.commands.respondSwift', 'Hız (swift) isteğine yanıt')}${text('chat.commands.swiftText', 'Hız metni')}</div>
            <div class="cp-grid">${check('chat.commands.requestBuff', 'HP buff yoksa iste')}${check('chat.commands.requestAc', 'AC yoksa iste')}
            ${check('chat.commands.requestSwift', 'Hız yoksa iste')}${check('chat.commands.requestResist', 'Direnç yoksa iste')}
            ${check('chat.commands.requestCure', 'Zehir / lanet varken cure iste')}</div>
            <div class="cp-grid">${check('chat.commands.respondCure', 'Cure isteğine yanıt')}${text('chat.commands.cureText', 'Cure metni')}
            ${check('chat.commands.respondTp', 'TP isteğine yanıt (Summon Friend)')}${text('chat.commands.tpText', 'TP metni')}
            ${check('chat.commands.respondEscape', 'Escape isteğine yanıt')}${text('chat.commands.escapeText', 'Escape metni')}</div>
            <div class="muted small">Birden çok komut virgülle yazılabilir (ör. 444,tptp); istekte ilki gönderilir.</div>
            <div class="cp-grid">${check('chat.commands.join', 'Katılma metnini yazanı partiye al')}${text('chat.commands.joinText', 'Katılma metni')}</div>
            <div class="muted small">Yanıtta sınıfın o türdeki kullanılabilir en yüksek seviyeli buff'ı atılır.</div>
          </fieldset>`;
        break;
      case 'tools': {
        const w = state.player?.world || {};
        const se = w.session || {};
        const pt = w.points || {};
        html = `<fieldset><legend>Oturum</legend>
            <div class="cp-kv"><span>Süre</span><span>${KO.formatDuration((se.seconds || 0) * 1000)}</span>
              <span>EXP</span><span>${formatNumber(se.exp)} (${formatNumber(se.expPerHour)} / saat)</span>
              <span>Noah</span><span>${formatNumber(se.coins)}</span><span>NP</span><span>${formatNumber(se.loyalty)}</span>
              <span>Öldürülen</span><span>${formatNumber(se.kills)}</span></div>
            <button class="cp-btn" data-tool="session.reset">Sıfırla</button></fieldset>
          <fieldset><legend>Puan dağıt</legend>
            ${pt.stats ? '' : '<div class="muted small">Manager bu karakterin puanlarını göndermiyor (Manager güncel değil ya da karakter oyunda değil)</div>'}
            <div class="cp-points">
              <div class="cp-points-head"><span>Stat</span><b>${pt.stat ?? 0}</b><span>dağıtılabilir</span></div>
              ${['STR', 'HP', 'DEX', 'INT', 'MP'].map((n, i) => `<div class="cp-point-row"><span>${n}</span>
                <b>${pt.stats?.[i] ?? '–'}</b><em>${pt.statBonus?.[i] ? '+' + pt.statBonus[i] : ''}</em>
                <button class="cp-btn cp-mini" data-stat="${i + 1}" ${(pt.stat || 0) > 0 ? '' : 'disabled'}>+</button></div>`).join('')}
            </div>
            <div class="cp-points">
              <div class="cp-points-head"><span>Skill</span><b>${pt.skill ?? 0}</b><span>dağıtılabilir</span></div>
              ${[5, 6, 7, 8].map((t, i) => `<div class="cp-point-row"><span>${escapeHtml(treeName(t))}</span>
                <b>${pt.trees?.[i] ?? '–'}</b><em></em>
                <button class="cp-btn cp-mini" data-tree="${t}" ${(pt.skill || 0) > 0 ? '' : 'disabled'}>+</button></div>`).join('')}
            </div>
          </fieldset>
          <fieldset><legend>Otomatik Stat & Skill Şablonu</legend>
            ${(() => {
              const ap = s.assistant?.autoPoints || {};
              const base = (state.classId || 0) % 100;
              const job = [1, 5, 6].includes(base) ? 'warrior' : [2, 7, 8].includes(base) ? 'rogue' : [3, 9, 10].includes(base) ? 'mage' : [4, 11, 12].includes(base) ? 'priest' : '';
              const bt = state.buildTemplates || { stats: [], skills: [] };
              const sortForJob = (list) => [...list].sort((a, b) => (a.job === job ? -1 : 1) - (b.job === job ? -1 : 1));
              const statOpts = [['', '— Seçilmedi —'], ...sortForJob(bt.stats || []).map((t) => [t.id, (t.job === job ? '★ ' : '') + t.name]), ['custom', 'Özel (elle hedef gir)']];
              const skillOpts = [['', '— Seçilmedi —'], ...sortForJob(bt.skills || []).map((t) => [t.id, (t.job === job ? '★ ' : '') + t.name]), ['custom', 'Özel (elle hedef gir)']];
              const statDesc = (bt.stats || []).find((t) => t.id === ap.statTemplate)?.desc || '';
              const skillDesc = (bt.skills || []).find((t) => t.id === ap.skillTemplate)?.desc || '';
              return `<div class="cp-grid">${check('assistant.autoPoints.enabled', 'Seviye atlayınca otomatik dağıt')}
                ${check('assistant.autoPoints.statEnabled', 'Stat puanlarını dağıt')}
                ${check('assistant.autoPoints.skillEnabled', 'Skill puanlarını dağıt')}</div>
                <div class="cp-grid" style="margin-top:6px">
                  ${select('assistant.autoPoints.statTemplate', 'Stat Şablonu', statOpts)}
                  ${select('assistant.autoPoints.skillTemplate', 'Skill Şablonu', skillOpts)}
                </div>
                ${statDesc ? `<div class="muted small">Stat: ${escapeHtml(statDesc)}</div>` : ''}
                ${skillDesc ? `<div class="muted small">Skill: ${escapeHtml(skillDesc)}</div>` : ''}
                ${ap.statTemplate === 'custom' ? `<div style="margin-top:6px">${text('assistant.autoPoints.statCustom', 'Özel Stat Hedefi (ör: STR:255, HP:255)')}</div>` : ''}
                ${ap.skillTemplate === 'custom' ? `<div style="margin-top:6px">${text('assistant.autoPoints.skillCustom', 'Özel Skill Hedefi (5/6/7/8, ör: 6:60, 5:45, 8:20)')}</div>` : ''}
                <div class="cp-actions" style="margin-top:8px">
                  <button type="button" class="cp-btn" data-apply-points="1">⚡ Şablonu Şimdi Dağıt</button>
                </div>
                <div class="muted small" style="margin-top:4px">Stat ve Skill şablonları birbirinden bağımsız seçilebilir. Değişiklik sonrası Kaydet'e basın; otomatik dağıtım açıkken her seviye atlayışında uygulanır.</div>`;
            })()}
          </fieldset>
          <fieldset${isKo1298() ? ' hidden' : ''}><legend>Genie</legend>
            <div class="muted small">Puan: ${w.genie?.points >= 0 ? w.genie.points : '?'} · ${w.genie?.active ? 'çalışıyor' : 'kapalı'}</div>
            <div class="cp-actions"><button class="cp-btn" data-genie="start">Başlat</button><button class="cp-btn" data-genie="stop">Durdur</button>
              <button class="cp-btn" data-genie="charge">Şarj et</button></div></fieldset>
          <fieldset${isKo1298() ? ' hidden' : ''}><legend>Madencilik / balıkçılık</legend>
            <div class="muted small">${escapeHtml(w.mining?.status || 'kapalı')}</div>
            <div class="cp-actions"><button class="cp-btn" data-mining="mine">Kaz (elde kazma)</button>
              <button class="cp-btn" data-mining="fish">Balık tut (elde olta)</button><button class="cp-btn" data-mining="stop">Durdur</button></div></fieldset>
          <fieldset><legend>Anvil Eşya Yükseltme (0x5B)</legend>
            <div class="muted small">Durum: <b>${escapeHtml(w.upgrade?.status || 'boşta')}</b> · ✓ ${w.upgrade?.succeeded || 0} / ✗ ${w.upgrade?.failed || 0}</div>
            <div class="cp-grid" style="margin-top:6px">
              <label>Anvil NPC ID (0: otomatik)<input type="number" min="0" max="65535" data-upg-field="npcId" value="${escapeHtml(state.upgradeForm?.npcId ?? 0)}"></label>
              <label>Tekrar (1-20)<input type="number" min="1" max="20" data-upg-field="repeat" value="${escapeHtml(state.upgradeForm?.repeat ?? 1)}"></label>
              <label>Eşya yuvaları (0-27, virgülle)<input type="text" placeholder="ör: 0,1,2" data-upg-field="itemSlots" value="${escapeHtml(state.upgradeForm?.itemSlots ?? '')}"></label>
              <label>Materyal yuvaları (0-27, virgülle)<input type="text" placeholder="ör: 27" data-upg-field="materialSlots" value="${escapeHtml(state.upgradeForm?.materialSlots ?? '')}"></label>
              <label class="cp-check"><input type="checkbox" data-upg-field="isAccessory" ${state.upgradeForm?.isAccessory ? 'checked' : ''}> Takı yükseltme (Accessory)</label>
            </div>
            <div class="cp-actions" style="margin-top:6px">
              <button class="cp-btn" data-upgrade="start" ${w.upgrade?.active ? 'disabled' : ''}>Yükseltmeyi Başlat</button>
              <button class="cp-btn" data-upgrade="stop" ${w.upgrade?.active ? '' : 'disabled'}>Durdur</button>
            </div>
            ${(w.upgrade?.logs?.length) ? `<div class="muted small" style="margin-top:6px;max-height:110px;overflow:auto;font-family:monospace">${w.upgrade.logs.slice(-8).map((l) => escapeHtml(l)).join('<br>')}</div>` : ''}
          </fieldset>`;
        break;
      }
    }
    $('setBody').innerHTML = html;
    $('saveInfo').textContent = state.dirty ? 'Kaydedilmemiş değişiklik var' : '';
  }

  // Değişen bölümler sırayla kaydedilir ve Manager'a uygulanır
  async function save() {
    const sections = [...state.dirtySections];
    if (!sections.length) sections.push(state.setTab);
    const errors = [];
    for (const section of sections) {
      try {
        const result = await api('PUT', '/api/automation', { manager: managerName, player: playerName, section, value: state.settings[section] });
        state.settings[section] = result.settings[section];
        state.dirtySections.delete(section);
        if (!result.applied) errors.push(`${section}: ${result.error}`);
      } catch (err) {
        errors.push(`${section}: ${err.message}`);
      }
    }
    state.dirty = state.dirtySections.size > 0;
    renderSettings();
    if (errors.length) toast(`Kaydedildi; Manager reddetti: ${errors.join(' · ')}`, true);
    else toast("Kaydedildi ve Manager'a uygulandı");
  }

  // ------------------------------------------------------------ Olaylar

  $('setBody').addEventListener('change', (e) => {
    const elQ = e.target;
    if (elQ.dataset?.qrulePickup || elQ.dataset?.qruleDisp) {
      const id = Number(elQ.dataset.qrulePickup || elQ.dataset.qruleDisp);
      const cur = state.itemRulesMap.get(id) || { pickup: true, disposition: "sell" };
      const next = elQ.dataset.qrulePickup
        ? { pickup: elQ.checked, disposition: cur.disposition }
        : { pickup: cur.pickup, disposition: elQ.value };
      setQuickItemRule(id, next, state.itemNamesMap.get(id) || "");
      return;
    }
    const el = e.target;
    if (el.dataset.upgField) {
      state.upgradeForm = state.upgradeForm || { npcId: 0, repeat: 1, itemSlots: '', materialSlots: '', isAccessory: false };
      state.upgradeForm[el.dataset.upgField] = el.type === 'checkbox' ? el.checked : el.value;
      return;
    }
    if (el.dataset.npcRole) {
      const [mode, id] = el.value.split(':');
      if (mode === 'nearest') state.settings.services[el.dataset.npcRole].npc = { mode, type: Number(id) };
      else if (mode === 'fixed') state.settings.services[el.dataset.npcRole].npc = { mode, positionId: Number(id) };
      markDirty('services');
      renderSettings();
      return;
    }
    if (el.dataset.supply !== undefined) {
      state.settings.services.supply.items[Number(el.dataset.supply)][el.dataset.key] = Number(el.value);
      markDirty('services');
      return;
    }
    if (el.dataset.rarity !== undefined) {
      const filter = state.settings.loot.filters[Number(el.dataset.rarity)];
      const set = new Set(filter.rarities || []);
      if (el.checked) set.add(Number(el.value)); else set.delete(Number(el.value));
      filter.rarities = [...set].sort((a, b) => a - b);
      markDirty('loot');
      return;
    }
    const path = el.dataset.path;
    if (!path) return;
    let value;
    if (el.dataset.ids !== undefined) value = el.value.split(/[\s,;]+/).map(Number).filter((n) => Number.isInteger(n) && n > 0);
    else if (el.tagName === 'SELECT' && (el.value === 'true' || el.value === 'false')) value = el.value === 'true';
    else if (el.type === 'checkbox') value = el.checked;
    else if (el.dataset.num !== undefined) {
      // Boş / geçersiz giriş kabul edilmez: sınırlara çekilir, boşsa önceki değer korunur
      if (el.value === '' || Number.isNaN(Number(el.value))) { el.value = numberValue(path, Number(el.min) || 0); return; }
      value = Math.min(Number(el.max ?? Infinity) || Infinity, Math.max(Number(el.min) || 0, Number(el.value)));
      el.value = value;
    }
    else if (el.dataset.list !== undefined) value = el.value.split('\n').map((v) => v.trim()).filter(Boolean);
    else if (el.tagName === 'SELECT' && /^\d+$/.test(el.value)) value = Number(el.value);
    else value = el.value;
    set(path, value);
  });

  $('setBody').addEventListener('click', async (e) => {
    const treeTab = e.target.closest('[data-picker] [data-tree]');
    if (treeTab) {
      pickerTab[treeTab.closest('[data-picker]').dataset.picker] = Number(treeTab.dataset.tree);
      renderSettings();
      return;
    }
    const skill = e.target.closest('[data-skill]');
    if (skill) {
      const path = skill.closest('[data-skills]').dataset.skills;
      const id = Number(skill.dataset.skill);
      const list = [...(get(path) || [])];
      if (path === 'assistant.buffs') {
        const i = list.findIndex((b) => Number(b?.skillId ?? b) === id);
        if (i >= 0) list.splice(i, 1);
        else {
          // İyileştirme (3. tür) kendine satırı HP eşiğiyle başlar; buff'lar bitince yeniden atılır
          const heal = state.skills.find((k) => k.id === id)?.type === 3;
          list.push(heal ? { skillId: id, enabled: true, mode: 'hp', threshold: 60 } : { skillId: id, enabled: true });
        }
      } else {
        const normalized = list.map((b) => Number(b?.skillId ?? b)).filter((n) => Number.isFinite(n) && n > 0);
        const i = normalized.indexOf(id);
        if (i >= 0) normalized.splice(i, 1); else normalized.push(id);
        list.splice(0, list.length, ...normalized);
      }
      set(path, list);
      renderSettings();
      return;
    }
    const pointAdd = e.target.closest('[data-point-add]');
    if (pointAdd) {
      if (pointAdd.dataset.pointAdd === 'map') {
        state.pickPoint = !state.pickPoint;
        if (state.pickPoint) toast('Haritada AoE noktasına tıklayın');
        renderSettings();
      } else {
        const pos = state.player?.world?.position;
        if (pos) addPoint(pos[0], pos[2]);
      }
      return;
    }
    const pointDel = e.target.closest('[data-point-del]');
    if (pointDel) {
      set('assistant.attack.points', (get('assistant.attack.points') || []).filter((_, i) => i !== Number(pointDel.dataset.pointDel)));
      renderSettings();
      return;
    }
    const healAdd = e.target.closest('[data-heal-add]');
    if (healAdd) {
      const rows = get('assistant.party.healMembers') || [];
      if (rows.length >= 8) return toast('En fazla 8 üye', true);
      set('assistant.party.healMembers', [...rows, { name: healAdd.dataset.healAdd, threshold: Number(get('assistant.party.healThreshold')) || 60 }]);
      renderSettings();
      return;
    }
    const healDel = e.target.closest('[data-heal-del]');
    if (healDel) {
      set('assistant.party.healMembers', (get('assistant.party.healMembers') || []).filter((_, i) => i !== Number(healDel.dataset.healDel)));
      renderSettings();
      return;
    }
    const monToggle = e.target.closest('[data-mon-toggle]');
    if (monToggle) {
      toggleMonster(Number(monToggle.dataset.monToggle));
      return;
    }
    if (e.target.closest('[data-mon-clear]')) {
      set('assistant.attack.monsterIds', []);
      renderSettings();
      renderNear(true);
      return;
    }
    const unfilter = e.target.closest('[data-unfilter]');
    if (unfilter) {
      set('assistant.attack.monsterIds', get('assistant.attack.monsterIds').filter((id) => id !== Number(unfilter.dataset.unfilter)));
      renderSettings();
      return;
    }
    const unavoid = e.target.closest('[data-unavoid]');
    if (unavoid) {
      set('assistant.attack.avoid', (get('assistant.attack.avoid') || []).filter((_, i) => i !== Number(unavoid.dataset.unavoid)));
      renderSettings();
      return;
    }
    const fillBtn = e.target.closest('[data-autofill]');
    if (fillBtn) {
      const kind = fillBtn.dataset.autofill;
      const openSkills = (state.skills || []).filter((s) => !s.emote && unlocked(s));
      const byStrength = (a, b) => ((b.tree >= 5 ? 1 : 0) - (a.tree >= 5 ? 1 : 0)) || ((b.level || 0) - (a.level || 0)) || ((b.mp || 0) - (a.mp || 0)) || (b.id - a.id);
      const dedupeBuffType = (list) => {
        const seen = new Set();
        return list.filter((s) => {
          const bt = Number(s.buffType || 0);
          if (!bt) return true;
          if (seen.has(bt)) return false;
          seen.add(bt);
          return true;
        });
      };
      const byBestHeal = (a, b) => {
        const aInst = (a.healAmount || 0) > 0 ? 1 : 0;
        const bInst = (b.healAmount || 0) > 0 ? 1 : 0;
        if (bInst !== aInst) return bInst - aInst;
        if ((b.healAmount || 0) !== (a.healAmount || 0)) return (b.healAmount || 0) - (a.healAmount || 0);
        if ((b.hotAmount || 0) !== (a.hotAmount || 0)) return (b.hotAmount || 0) - (a.hotAmount || 0);
        return byStrength(a, b);
      };
      const isHeal = (s) => s.type === 3 && ((s.healAmount || 0) > 0 || (s.hotAmount || 0) > 0 || ((s.healAmount || 0) === 0 && (s.hotAmount || 0) === 0));
      const ground = (s) => [10, 11, 12, 16].includes(s.target);
      if (kind === 'attack') {
        const incAoe = !!get('assistant.autoSkills.includeAoe');
        const maxN = Math.max(1, Math.min(12, Number(get('assistant.autoSkills.maxAttack')) || 4));
        const ids = openSkills.filter((s) => s.type !== 4 && (s.target === 7 || (incAoe && ground(s)))).sort(byStrength).slice(0, maxN).map((s) => s.id);
        if (!ids.length) return toast('Açık atak skill bulunamadı', true);
        set('assistant.attack.skillIds', ids);
        toast(`${ids.length} açık atak skill dolduruldu (Kaydet ile uygulayın)`);
      } else if (kind === 'debuff') {
        const ids = dedupeBuffType(openSkills.filter((s) => s.type === 4 && (s.target === 7 || ground(s))).sort(byStrength)).slice(0, 6).map((s) => s.id);
        if (!ids.length) return toast('Açık DB/debuff skill bulunamadı', true);
        set('assistant.attack.debuffSkillIds', ids);
        toast(`${ids.length} açık DB skill dolduruldu (Kaydet ile uygulayın)`);
      } else if (kind === 'buffs') {
        const ids = dedupeBuffType(openSkills.filter((s) => s.type === 4 && [1, 2, 3, 4, 6, 36].includes(s.target)).sort(byStrength)).slice(0, 6).map((s) => s.id);
        if (!ids.length) return toast('Açık buff skill bulunamadı', true);
        const cur = get('assistant.buffs') || [];
        const byId = new Map(cur.map((b) => [Number(b?.skillId ?? b), b]));
        set('assistant.buffs', ids.map((id) => byId.get(id) || { skillId: id, enabled: true, mode: 'buff', threshold: 70, intervalSeconds: 60 }));
        toast(`${ids.length} açık buff dolduruldu (Kaydet ile uygulayın)`);
      } else if (kind === 'partyBuffs') {
        const ids = dedupeBuffType(openSkills.filter((s) => s.type === 4 && [2, 3, 4, 6, 36].includes(s.target)).sort(byStrength)).slice(0, 6).map((s) => s.id);
        if (!ids.length) return toast('Açık parti buff skill bulunamadı', true);
        set('assistant.party.buffs', ids);
        toast(`${ids.length} açık parti buff dolduruldu (Kaydet ile uygulayın)`);
      } else if (kind === 'partyHeal') {
        const single = openSkills.filter((s) => isHeal(s) && [2, 3].includes(s.target)).sort(byBestHeal)[0];
        const grp = openSkills.filter((s) => isHeal(s) && [6, 13, 15].includes(s.target)).sort(byBestHeal)[0];
        const hasCure = openSkills.some((s) => s.type === 5);
        if (!single && !grp && !hasCure) return toast('Açık Heal / Cure skill bulunamadı', true);
        if (single) set('assistant.party.healSkill', single.id);
        if (grp) set('assistant.party.groupHealSkill', grp.id);
        if (hasCure) set('assistant.party.cure', true);
        toast(`Seçildi: ${[single?.name, grp?.name, hasCure ? 'Cure' : ''].filter(Boolean).join(' · ')} (Kaydet ile uygulayın)`);
      }
      renderSettings();
      return;
    }
    const tool = e.target.closest('[data-tool], [data-stat], [data-tree]:not([data-picker] [data-tree]), [data-genie], [data-mining]');
    if (tool && !tool.closest('[data-picker]')) {
      if (tool.dataset.tool) await action(tool.dataset.tool);
      else if (tool.dataset.stat) await action('stat.add', { type: Number(tool.dataset.stat) });
      else if (tool.dataset.tree) await action('skill.addPoint', { tree: Number(tool.dataset.tree) });
      else if (tool.dataset.genie) await action('genie', { mode: tool.dataset.genie });
      else if (tool.dataset.mining) await action('mining', { mode: tool.dataset.mining });
      return;
    }
    const applyPts = e.target.closest('[data-apply-points]');
    if (applyPts) {
      try {
        if (state.dirtySections.has('assistant')) await save();
        const r = await api('POST', '/api/automation/apply-points', { manager: managerName, player: playerName });
        if (r?.applied) {
          const parts = [];
          for (const st of r.stats || []) parts.push(`+${st.count} ${st.name}`);
          for (const sk of r.skills || []) parts.push(`+${sk.count} ${treeName(sk.tree)}`);
          toast(`Puanlar dağıtıldı: ${parts.join(', ')}`);
        } else {
          toast('Dağıtılacak uygun puan yok (şablon seçili ve boş puan olmalı)', true);
        }
      } catch (err) { toast(err.message, true); }
      return;
    }
    const upgBtn = e.target.closest('[data-upgrade]');
    if (upgBtn) {
      if (upgBtn.dataset.upgrade === 'stop') {
        await action('upgrade.stop');
      } else {
        const f = state.upgradeForm || {};
        const parseSlots = (s) => String(s || '').split(/[,\s]+/).map((x) => Number(x)).filter((n) => Number.isInteger(n) && n >= 0 && n < 28);
        const itemSlots = parseSlots(f.itemSlots);
        const materialSlots = parseSlots(f.materialSlots);
        if (!itemSlots.length || !materialSlots.length) return toast('Eşya ve materyal yuvalarını girin (0-27)', true);
        await action('upgrade.start', {
          npcId: Number(f.npcId) || 0,
          itemSlots,
          materialSlots,
          repeat: Math.max(1, Math.min(20, Number(f.repeat) || 1)),
          isAccessory: !!f.isAccessory,
        });
      }
      return;
    }
    const center = e.target.closest('[data-center]');
    if (center) {
      const pos = state.player?.world?.position;
      const attack = state.settings.assistant.attack;
      const mode = center.dataset.center;
      if (mode === 'set' && pos) attack.center = [pos[0], pos[2]];
      else if (mode === 'clear') delete attack.center;
      else if (mode === 'corner1' && pos) {
        state.rectCorner = [pos[0], pos[2]];
        renderSettings();
        return; // ikinci köşe işaretlenince ayar değişir
      } else if (mode === 'corner2' && pos && state.rectCorner) {
        const [x1, z1] = state.rectCorner;
        if (Math.abs(pos[0] - x1) < 2 || Math.abs(pos[2] - z1) < 2) return toast('Köşeler en az 2 m ayrı olmalı (iki eksende de)', true);
        attack.rect = [x1, z1, pos[0], pos[2]];
        state.rectCorner = null;
      } else if (mode === 'rect-clear') delete attack.rect;
      else if (mode === 'avoid' && pos) {
        attack.avoid = [...(attack.avoid || []), { x: pos[0], z: pos[2], radius: attack.avoidRadius || 8 }].slice(0, 32);
      } else return;
      markDirty('assistant');
      renderSettings();
      return;
    }
    const run = e.target.closest('[data-run]');
    if (run) {
      if (state.dirty) await save();
      if (await action('services.run', { service: run.dataset.run })) toast('Hizmet başladı');
      return;
    }
    const ruleTab = e.target.closest('[data-rule-tab]');
    if (ruleTab) {
      state.ruleFilterTab = ruleTab.dataset.ruleTab;
      renderSettings();
      return;
    }
    const ruleDel = e.target.closest('[data-qrule-del]');
    if (ruleDel) {
      await setQuickItemRule(Number(ruleDel.dataset.qruleDel), null);
      return;
    }
    if (e.target.closest('[data-qrule-add]')) {
      const id = Number($('qRuleAddId')?.value || 0);
      const disp = $('qRuleAddDisp')?.value || 'sell';
      if (!id) return toast('Geçerli bir eşya ID girin', true);
      await setQuickItemRule(id, { pickup: disp !== 'delete', disposition: disp });
      return;
    }
    if (e.target.id === 'btnFilterAdd') {
      state.settings.loot.filters = [...(state.settings.loot.filters || []), { name: '', enabled: true, pickup: true, disposition: 'keep', minUpgrade: 0, minPrice: 0, nameContains: '', itemIds: [], rarities: [] }];
      markDirty('loot');
      renderSettings();
      return;
    }
    const filterDel = e.target.closest('[data-filter-del]');
    if (filterDel) {
      state.settings.loot.filters.splice(Number(filterDel.dataset.filterDel), 1);
      markDirty('loot');
      renderSettings();
      return;
    }
    const filterUp = e.target.closest('[data-filter-up]');
    if (filterUp) {
      const i = Number(filterUp.dataset.filterUp);
      const list = state.settings.loot.filters;
      [list[i - 1], list[i]] = [list[i], list[i - 1]];
      markDirty('loot');
      renderSettings();
      return;
    }
    if (e.target.id === 'btnSupplyAdd') {
      state.settings.services.supply.items.push({ itemId: 0, minCount: 10, targetCount: 100 });
      markDirty('services');
      renderSettings();
      return;
    }
    const del = e.target.closest('[data-supply-del]');
    if (del) {
      state.settings.services.supply.items.splice(Number(del.dataset.supplyDel), 1);
      markDirty('services');
      renderSettings();
    }
  });

  $('nearList').addEventListener('click', async (e) => {
    const b = e.target.closest('button');
    if (!b) return;
    if (b.dataset.gear) showGear(Number(b.dataset.gear));
    else if (b.dataset.invite) await action('party.invite', { name: b.dataset.invite });
    else if (b.dataset.trade) await action('trade.request', { id: Number(b.dataset.trade) });
    else if (b.dataset.pm) {
      $('chatChannel').value = 'pm';
      $('chatTo').hidden = false;
      $('chatTo').value = b.dataset.pm;
      $('chatText').focus();
    } else if (b.dataset.allow) {
      if (!state.settings) return;
      const list = state.settings.requests.party.allowedNames || [];
      state.settings.requests.party.allowedNames = list.includes(b.dataset.allow) ? list.filter((n) => n !== b.dataset.allow) : [...list, b.dataset.allow];
      markDirty('requests');
      if (state.setTab === 'requests') renderSettings();
      renderNear(true);
      toast('Parti izin listesi değişti; Kaydet ile uygulanır');
    }
    else if (b.dataset.talk) {
      state.talkShop = { npcId: Number(b.dataset.talk), until: Date.now() + 15000 };
      const r = await action('npc.talk', { id: Number(b.dataset.talk) });
      if (r?.approaching) toast(`NPC uzakta (${fmt1(r.distance)} m), yanına gidiliyor; varınca konuşulacak`);
      if (r) setTimeout(fetchWorld, 400);
    } else if (b.dataset.shop) { if (await action('shop.open', { npcId: Number(b.dataset.shop) })) showItemsTab('shop'); }
    else if (b.dataset.bank) { if (await action('bank.open', { npcId: Number(b.dataset.bank) })) showItemsTab('bank'); }
    else if (b.dataset.target) await action('target.select', { id: Number(b.dataset.target) });
    else if (b.dataset.go) {
      const [x, z] = b.dataset.go.split(',').map(Number);
      await action('move.to', { x, z });
    } else if (b.dataset.filter) {
      const ssid = Number(b.dataset.filter);
      const list = get('assistant.attack.monsterIds') || [];
      set('assistant.attack.monsterIds', list.includes(ssid) ? list.filter((v) => v !== ssid) : [...list, ssid]);
      if (state.setTab === 'assistant') renderSettings();
      renderNear(true);
    } else if (b.dataset.service) {
      const npc = JSON.parse(b.dataset.service);
      const role = await KO.modal({
        title: `Hizmet NPC'si: ${npc.name || '#' + npc.ssid}`,
        body: `<label class="field">Bu NPC hangi hizmet için kullanılsın?
          <select name="role"><option value="repair">Tamir</option><option value="sell">Satış</option>
          <option value="supply">İkmal</option><option value="bank">Banka</option></select></label>`,
        submitText: 'Seç',
        onSubmit: (form) => form.role.value,
      });
      if (!role) return;
      set(`services.${role}.npc`, npc);
      state.setTab = 'services';
      document.querySelectorAll('#setTabs button').forEach((x) => x.classList.toggle('active', x.dataset.tab === 'services'));
      renderSettings();
    }
  });

  $('nearTabs').addEventListener('click', (e) => {
    const b = e.target.closest('button[data-tab]');
    if (!b) return;
    state.nearTab = b.dataset.tab;
    document.querySelectorAll('#nearTabs button').forEach((x) => x.classList.toggle('active', x === b));
    renderNear(true);
  });

  $('setBody').addEventListener('click', (e) => {
    const b = e.target.closest('button[data-subtab]');
    if (!b) return;
    state.assistTab = b.dataset.subtab;
    renderSettings();
  });

  $('setTabs').addEventListener('click', (e) => {
    const b = e.target.closest('button[data-tab]');
    if (!b) return;
    // Değişiklikler sekmeler arasında korunur; Kaydet değişen tüm bölümleri kaydeder
    state.setTab = b.dataset.tab;
    document.querySelectorAll('#setTabs button').forEach((x) => x.classList.toggle('active', x === b));
    renderSettings();
  });

  document.addEventListener('click', async (e) => {
    const b = e.target.closest('[data-act]');
    if (!b) return;
    const act = b.dataset.act;
    if (act === 'player.sit' && state.player?.world?.sitting && !(await trainingMoveOk())) return;
    if (act === 'target.clear') await action('target.select', { id: 0 });
    else await action(act, {});
  });

  // Oyundaki karakteri / bağlanılan sunucuyu oyun hesabına eşleştirir (Hesaplar + Eşleştirme kayıtları)
  $('bindBox').addEventListener('click', async (e) => {
    const b = e.target.closest('[data-bind]');
    if (!b) return;
    const what = b.dataset.bind;
    const info = state.player?.info || {};
    const w = state.player?.world || {};
    const text = what === 'character'
      ? `${playerName} hesabının karakteri "${info.characterName || '?'}" olarak kaydedilecek; sonraki girişlerde bu karakter seçilir.`
      : `${playerName} hesabının sunucusu "${w.server || '?'}${w.channel ? ` · ${w.channel}` : ''}" olarak kaydedilecek; sonraki girişlerde bu sunucu seçilir.`;
    if (!(await KO.confirm(text, { title: what === 'character' ? 'Karakteri hesaba eşleştir' : 'Sunucuyu hesaba eşleştir', confirmText: 'Eşleştir' }))) return;
    try {
      const r = await api('POST', '/api/admin/pairing/bind', { manager: managerName, player: playerName, what });
      toast(what === 'character' ? `${r.characterName} hesaba eşleştirildi` : `${r.serverName}${r.channelName ? ` · ${r.channelName}` : ''} hesaba eşleştirildi${r.serverLinked ? '' : ' (Sunucular sayfasında aynı adlı kayıt yok)'}`);
    } catch (err) {
      toast(err.message, true);
    }
  });

  $('partyInvite').addEventListener('click', (e) => {
    const b = e.target.closest('[data-party]');
    if (b) action('party.reply', { accept: b.dataset.party === '1' });
  });
  $('tradeBox')?.addEventListener('click', (e) => {
    const b = e.target.closest('[data-trade-act]');
    if (!b) return;
    const act = b.dataset.tradeAct;
    if (act === 'accept') action('trade.reply', { accept: true });
    else if (act === 'decline') action('trade.reply', { accept: false });
    else if (act === 'decide') action('trade.decide', {});
    else if (act === 'cancel') action('trade.cancel', {});
  });

  $('btnMove').addEventListener('click', async () => {
    if (await trainingMoveOk()) action('move.to', { x: Number($('mX').value), z: Number($('mZ').value) });
  });
  for (const id of ['mX', 'mZ']) $(id).addEventListener('input', () => mapView.pick(parseFloat($('mX').value), parseFloat($('mZ').value)));
  $('btnStop').addEventListener('click', () => action('move.stop'));
  $('btnSave').addEventListener('click', save);
  // Aktif / Pasif: iksir, kendine / parti skill'i, iyileştirme, cure, dinlenme, lider takibi, oto kutu
  $('btnActive').addEventListener('click', async () => {
    if (!state.settings?.assistant) return toast('Otomasyon ayarları henüz yüklenmedi', true);
    const next = !((state.player?.world?.assistant || state.world?.assistant)?.active ?? state.settings.assistant.enabled);
    state.settings.assistant.enabled = next;
    markDirty('assistant');
    await save();
    if (!state.dirtySections.has('assistant')) toast(next ? 'Aktif: destek işleri çalışıyor' : 'Pasif: destek işleri durdu');
    if (state.setTab === 'assistant') renderSettings();
  });
  // Bot (tek düğme): durmuşsa başlatır (yalnız saldırı; saldırı ayarı açılır), çalışıyorsa botu ve hizmet gezisini durdurur
  $('btnBot').addEventListener('click', async () => {
    const running = (state.player?.world?.assistant || state.world?.assistant)?.running;
    if (running) {
      await action('assistant.stop', {}, true);
      await action('services.stop', {}, true);
      toast('Bot durdu; Aktif işler sürüyor');
      return;
    }
    if (!state.settings?.assistant) return toast('Otomasyon ayarları henüz yüklenmedi', true);
    if (!state.settings.assistant.attack.enabled) {
      state.settings.assistant.attack.enabled = true;
      markDirty('assistant');
    }
    if (state.dirtySections.has('assistant')) await save();
    if (await action('assistant.start')) toast('Bot başladı (saldırı)');
  });
  $('btnInvite').addEventListener('click', () => action('party.invite', { name: $('partyName').value.trim() }));
  $('btnLeave').addEventListener('click', () => action('party.leave'));
  $('chatChannel').addEventListener('change', () => { $('chatTo').hidden = $('chatChannel').value !== 'pm'; });
  async function sendChat() {
    const textValue = $('chatText').value.trim();
    if (!textValue) return;
    const channel = $('chatChannel').value;
    const ok = channel === 'pm'
      ? await action('chat.pm', { name: $('chatTo').value.trim(), text: textValue })
      : await action('chat.send', { channel: Number(channel), text: textValue });
    if (ok) $('chatText').value = '';
  }
  $('btnChat').addEventListener('click', sendChat);
  $('chatText').addEventListener('keydown', (e) => { if (e.key === 'Enter') sendChat(); });

  // ------------------------------------------------------------ Eşyalar (envanter, banka, VIP, dükkan)
  //
  // Veri: player.details (Manager'ın envanter / ekipman / banka / VIP listeleri, index'li). Pencere çizimi
  // KO.itemWindows (div ızgara); yuvalara depo + index eklenir, sürükle-bırak ve menü buradan eylemlere dönüşür.

  const items = { tab: 'bag', info: null, drag: null, key: '', menuOpen: false };

  async function pollItems() {
    if (state.player?.stage === 'InGame' && !document.hidden) {
      const result = await socket.command(managerName, 'player.details', { name: playerName });
      if (result.ok) {
        const info = result.data.info || {};
        const key = JSON.stringify([info.inventory, info.equipment, info.bank, info.vipStorage, info.gold, info.bankGold, state.player?.world?.npc]);
        if (key !== items.key && !items.menuOpen && !items.drag) {
          items.key = key;
          items.info = info;
          renderItems();
        }
      }
    }
    setTimeout(pollItems, 2000);
  }

  const npcInfo = () => state.player?.world?.npc || state.world?.npc || {};
  // En yakın bankacı: Data.db NpcPosition banka türü (3) ile aynı adlı ya da [Inn Hostess] NPC'si
  function nearestBanker() {
    const here = state.player?.world?.position || state.world?.position;
    const bankNames = new Set((state.gameData?.npcPositions || []).filter((p) => p.type === 3).map((p) => p.name.toLowerCase()));
    let best = null;
    for (const n of state.world?.npcList || []) {
      if (n.monster || n.dead) continue;
      const name = String(n.name || '');
      if (!bankNames.has(name.toLowerCase()) && !/^\[inn hostess\]/i.test(name)) continue;
      const d = here && n.position ? Math.hypot(n.position[0] - here[0], n.position[2] - here[2]) : Infinity;
      if (!best || d < best.d) best = { id: n.id, name, d };
    }
    return best;
  }
  const byIndex = (list) => new Map((list || []).map((it) => [it.index, it]));

  function itemAt(store, index) {
    const info = items.info || {};
    const list = { inventory: info.inventory, equipment: info.equipment, bank: info.bank, vip: info.vipStorage }[store];
    return byIndex(list).get(index) || null;
  }

  // Çizilen pencerenin yuvalarına depo ve index (DOM sırası = yuva sırası)
  function annotate(container, kind, store) {
    const win = container.querySelector(`.ko-window[data-window="${kind}"]`);
    if (!win) return;
    [...win.querySelectorAll('.ko-slot')].filter((el) => !el.classList.contains('disabled')).forEach((el, i) => {
      el.dataset.store = store;
      el.dataset.index = i;
      const it = itemAt(store, i);
      if (it && it.id && it.name) state.itemNamesMap.set(Number(it.id), it.name);
      if (it && !el.classList.contains('ghost')) el.draggable = true;
      if (store === 'inventory' && it && it.id) {
        const rule = state.itemRulesMap.get(Number(it.id));
        const tag = rule && RULE_BADGE[rule.disposition];
        if (tag) {
          const badge = document.createElement('span');
          badge.className = `cp-rule-tag cp-rule-${rule.disposition}`;
          badge.textContent = tag;
          el.appendChild(badge);
        }
      }
    });
  }

  async function renderItems() {
    const box = $('itemBody');
    const info = items.info;
    const npc = npcInfo();
    $('npcStatus').textContent = npc.result || '';
    if (!info) {
      box.innerHTML = '<div class="muted small">Yükleniyor…</div>';
      return;
    }
    const inventory = await KO.itemWindows.render('inventory', info);
    if (items.tab === 'bag') {
      box.innerHTML = `<div class="cp-item-row">${await KO.itemWindows.render('equipment', info)}${inventory}</div>`;
      annotate(box, 'equipment', 'equipment');
    } else if (items.tab === 'bank') {
      const open = npc.kind === 'bank' && npc.open;
      const banker = open ? null : nearestBanker();
      const pending = npc.kind === 'bank' && npc.waiting;
      const status = npc.kind === 'bank' && npc.result ? ` · ${escapeHtml(npc.result)}` : '';
      box.innerHTML = `<div class="cp-item-bar">${open ? '<span class="text-ok">Banka açık · Noah değerine tıklayarak yatır / çek</span>'
          : `<span class="${pending ? 'text-warn' : 'muted'}">Banka kapalı${status}</span>`}
          <span class="cp-fill"></span>
          ${open ? '<button class="cp-btn" data-npc-close>Kapat</button>'
            : banker ? `<button class="cp-btn" data-bank-near="${banker.id}" ${pending ? 'disabled' : ''} title="${fmt1(banker.d)} m · uzaksa yanına yürünür">${escapeHtml(banker.name)} ile bankayı aç</button>`
              : '<span class="muted small">Çevrede bankacı (Inn Hostess) yok</span>'}</div>
        <div class="cp-item-row">${await KO.itemWindows.render('bank', info)}${inventory}</div>`;
      annotate(box, 'bank', 'bank');
      if (open) {
        box.querySelector('.ko-window[data-window="bank"] .ko-noah')?.setAttribute('data-coins', 'withdraw');
        box.querySelector('.ko-window[data-window="inventory"] .ko-noah')?.setAttribute('data-coins', 'deposit');
      }
    } else if (items.tab === 'vip') {
      box.innerHTML = `<div class="cp-item-bar"><button class="cp-btn" data-vip-open>VIP depoyu aç</button><span class="cp-fill"></span></div>
        <div class="cp-item-row">${await KO.itemWindows.render('vip', info)}${inventory}</div>`;
      annotate(box, 'vip', 'vip');
    } else if (items.tab === 'shop') {
      const open = npc.kind === 'shop' && npc.open;
      const list = open ? npc.items || [] : [];
      const empty = open ? "Bu dükkanın ürün listesi Data.db'de yok" : 'Ürün yok';
      box.innerHTML = `<div class="cp-item-bar">${open ? `<span class="text-ok">Dükkan açık (grup ${npc.groupId})</span>` : '<span class="muted">Dükkan kapalı: Çevre → NPC → Dükkan</span>'}
          <span class="cp-fill"></span>
          <button class="cp-btn" data-repair-all ${open ? '' : 'disabled'}>Hepsini tamir et</button>
          <button class="cp-btn" data-npc-close ${npc.kind ? '' : 'disabled'}>Kapat</button></div>
        <div class="cp-item-row">
          <div class="cp-shop" data-store="shop">${list.length ? list.map((it) => `<div class="cp-shop-item" data-buy="${it.id}" data-stackable="${it.stackable ? 1 : 0}" title="Satın al">
              ${KO.icons.item(it.id, { context: 'inventory', size: 'sm' })}<span>${escapeHtml(it.name)}</span><b>${formatNumber(it.price)}</b></div>`).join('')
            : `<div class="muted small">${empty}</div>`}</div>
          ${inventory}
        </div>`;
    }
    annotate(box, 'inventory', 'inventory');
  }

  // Yığılan eşyada adet sorulur (div pencere)
  async function askCount(item, title) {
    const max = Math.max(1, item?.count || 1);
    if (max <= 1) return 1;
    const value = await KO.modal({
      title,
      body: `<label class="field">Adet (1-${max}) <input name="count" type="number" min="1" max="${max}" value="${max}" required></label>`,
      submitText: 'Tamam',
      onSubmit: (form) => Number(form.count.value),
    });
    return value && value >= 1 && value <= max ? value : null;
  }

  async function sell(index) {
    const item = itemAt('inventory', index);
    if (!item) return;
    const count = await askCount(item, `${item.name} · satılacak adet`);
    if (count) await action('shop.sell', { slot: index, count });
  }

  async function transfer(from, fromIndex, to, toIndex) {
    const item = itemAt(from, fromIndex);
    if (!item) return;
    const pair = `${from}>${to}`;
    if (['inventory>inventory', 'inventory>equipment', 'equipment>inventory', 'equipment>equipment'].includes(pair)) {
      return action('item.move', { from, fromSlot: fromIndex, to, toSlot: toIndex });
    }
    if (pair === 'inventory>shop') return sell(fromIndex);
    const routes = {
      'inventory>bank': ['bank.deposit', { slot: fromIndex, bankSlot: toIndex }],
      'bank>inventory': ['bank.withdraw', { bankSlot: fromIndex, slot: toIndex }],
      'inventory>vip': ['vip.deposit', { slot: fromIndex, vipSlot: toIndex }],
      'vip>inventory': ['vip.withdraw', { vipSlot: fromIndex, slot: toIndex }],
    };
    if (!routes[pair]) return toast('Bu taşıma desteklenmiyor', true);
    const count = await askCount(item, `${item.name} · adet`);
    if (count) await action(routes[pair][0], { ...routes[pair][1], count });
  }

  // Tıklama menüsü (div)
  function closeMenu() {
    document.querySelector('.cp-menu')?.remove();
    items.menuOpen = false;
  }
  // Panoya kopyalar; güvenli olmayan bağlamda (http + IP) navigator.clipboard yoktur, eski yöntem kullanılır
  async function copyText(text, message) {
    try {
      if (navigator.clipboard && window.isSecureContext) await navigator.clipboard.writeText(text);
      else {
        const area = document.createElement('textarea');
        area.value = text;
        area.style.cssText = 'position:fixed;left:-9999px;top:0';
        document.body.append(area);
        area.select();
        const ok = document.execCommand('copy');
        area.remove();
        if (!ok) throw new Error('kopyalanamadı');
      }
      toast(message);
    } catch {
      toast(`Kopyalanamadı, ID: ${text}`, true);
    }
  }

  function openMenu(slot, x, y) {
    closeMenu();
    const store = slot.dataset.store;
    const index = Number(slot.dataset.index);
    const item = itemAt(store, index);
    if (!item) return;
    const npc = npcInfo();
    const withCount = (name, args) => async () => {
      const count = await askCount(item, `${item.name} · adet`);
      if (count) action(name, { ...args, count });
    };
    const entries = [];
    if (store === 'inventory') {
      entries.push(['Kullan', () => action('item.use', { id: item.id })]);
      if (npc.kind === 'bank' && npc.open) entries.push(['Bankaya koy', withCount('bank.deposit', { slot: index })]);
      if (!isKo1298()) entries.push(['VIP depoya koy', withCount('vip.deposit', { slot: index })]);
      if (npc.kind === 'shop' && npc.open) {
        entries.push(['Sat', () => sell(index)]);
        entries.push(['Tamir et', () => action('shop.repair', { storage: 'inventory', slot: index })]);
      }
      entries.push(['Sil', async () => {
        if (await KO.confirm(`${item.name} silinsin mi?`, { title: 'Eşya sil', confirmText: 'Sil', danger: true })) action('item.delete', { slot: index });
      }]);
      const curRule = state.itemRulesMap.get(Number(item.id));
      const curDisp = curRule?.disposition || '';
      entries.push(null);
      entries.push([curDisp === 'sell' ? '✓ Satılacak (işareti kaldır)' : '💰 Satılacak olarak işaretle', () =>
        setQuickItemRule(item.id, curDisp === 'sell' ? null : { pickup: true, disposition: 'sell' }, item.name)]);
      entries.push([curDisp === 'delete' ? '✓ Çöpe atılacak (işareti kaldır)' : '🗑️ Çöpe atılacak olarak işaretle', () =>
        setQuickItemRule(item.id, curDisp === 'delete' ? null : { pickup: false, disposition: 'delete' }, item.name)]);
      entries.push([curDisp === 'protect' ? '✓ Korunan (işareti kaldır)' : '🛡️ Satıştan koru', () =>
        setQuickItemRule(item.id, curDisp === 'protect' ? null : { pickup: true, disposition: 'protect' }, item.name)]);
      entries.push([curDisp === 'warehouse' ? '✓ Bankaya bırak (işareti kaldır)' : '🏦 Bankaya bırak', () =>
        setQuickItemRule(item.id, curDisp === 'warehouse' ? null : { pickup: true, disposition: 'warehouse' }, item.name)]);
    } else if (store === 'equipment') {
      entries.push(['Çıkar', () => {
        const free = Array.from({ length: 28 }, (_, i) => i).find((i) => !itemAt('inventory', i));
        if (free === undefined) return toast('Envanterde yer yok', true);
        return action('item.move', { from: 'equipment', fromSlot: index, to: 'inventory', toSlot: free });
      }]);
      if (npc.kind === 'shop' && npc.open) entries.push(['Tamir et', () => action('shop.repair', { storage: 'equipment', slot: index })]);
    } else if (store === 'bank') {
      entries.push(['Envantere al', withCount('bank.withdraw', { bankSlot: index })]);
    } else if (store === 'vip') {
      entries.push(['Envantere al', withCount('vip.withdraw', { vipSlot: index })]);
    }
    entries.push([`Eşya ID kopyala (${item.id})`, () => copyText(String(item.id), `Eşya ID kopyalandı: ${item.id}`)]);
    showMenu(`${item.name || '#' + item.id}${item.count > 1 ? ` · ${item.count}` : ''}`, entries, x, y);
  }

  // Başlık + düğmeler: [[etiket, işlev], ...]
  function showMenu(title, entries, x, y) {
    closeMenu();
    const menu = document.createElement('div');
    menu.className = 'cp-menu';
    menu.innerHTML = `<div class="cp-menu-title">${escapeHtml(title)}</div>
      ${entries.map((e, i) => e ? `<button type="button" data-i="${i}">${escapeHtml(e[0])}</button>` : '<hr class="cp-menu-sep">').join('')}`;
    menu.style.left = `${Math.min(x, window.innerWidth - 200)}px`;
    menu.style.top = `${Math.max(8, Math.min(y, window.innerHeight - 50 - entries.length * 30))}px`;
    menu.addEventListener('click', (e) => {
      const b = e.target.closest('button[data-i]');
      if (!b) return;
      closeMenu();
      entries[Number(b.dataset.i)][1]();
    });
    document.body.appendChild(menu);
    items.menuOpen = true;
  }
  document.addEventListener('mousedown', (e) => { if (!e.target.closest('.cp-menu')) closeMenu(); });

  // Buff ikonları: tık menü (Skill ID kopyala, iptal), çift tık iptal. Liste her saniye yeniden çizildiği için
  // çift tık, aynı skill'e 400 ms içinde iki tıklama olarak sayılır (dblclick olayı yenilenen öğede kaybolur).
  let buffClick = { skill: 0, at: 0 };
  const cancelBuff = async (skillId, name) => {
    closeMenu();
    if (await action('buff.cancel', { skillId })) toast(`${name || skillId} iptal isteği gönderildi`);
  };
  $('cBuffs').addEventListener('click', (e) => {
    const icon = e.target.closest('.cp-buff[data-skill]');
    if (!icon) return;
    const skillId = Number(icon.dataset.skill), name = icon.dataset.name || '';
    const now = Date.now();
    if (buffClick.skill === skillId && now - buffClick.at < 400) {
      buffClick = { skill: 0, at: 0 };
      cancelBuff(skillId, name);
      return;
    }
    buffClick = { skill: skillId, at: now };
    showMenu(name || `Skill ${skillId}`, [
      [`Skill ID kopyala (${skillId})`, () => copyText(String(skillId), `Skill ID kopyalandı: ${skillId}`)],
      ['Buff\'ı iptal et', () => cancelBuff(skillId, name)],
    ], e.clientX, e.clientY);
  });

  const itemBody = $('itemBody');
  itemBody.addEventListener('click', async (e) => {
    const slot = e.target.closest('.ko-slot[data-store]');
    if (slot && itemAt(slot.dataset.store, Number(slot.dataset.index))) {
      openMenu(slot, e.clientX, e.clientY);
      return;
    }
    const buy = e.target.closest('[data-buy]');
    if (buy) {
      const count = buy.dataset.stackable === '1' ? await KO.modal({
        title: `${buy.querySelector('span')?.textContent || ''} · satın al`,
        body: '<label class="field">Adet <input name="count" type="number" min="1" max="9999" value="1" required></label>',
        submitText: 'Satın al',
        onSubmit: (form) => Number(form.count.value),
      }) : 1;
      if (count) await action('shop.buy', { itemId: Number(buy.dataset.buy), count });
      return;
    }
    const coins = e.target.closest('[data-coins]');
    if (coins) {
      const info = items.info || {};
      const deposit = coins.dataset.coins === 'deposit';
      const max = (deposit ? info.gold : info.bankGold) || 0;
      const amount = await KO.modal({
        title: deposit ? 'Bankaya Noah yatır' : 'Bankadan Noah çek',
        body: `<label class="field">Miktar (en fazla ${formatNumber(max)}) <input name="amount" type="number" min="1" max="${max}" required></label>`,
        submitText: 'Tamam',
        onSubmit: (form) => Number(form.amount.value),
      });
      if (amount) await action('bank.coins', { mode: coins.dataset.coins, amount });
      return;
    }
    const bankNear = e.target.closest('[data-bank-near]');
    if (bankNear) {
      if (await action('bank.open', { npcId: Number(bankNear.dataset.bankNear) })) toast('Bankacıya gidiliyor / banka açılıyor');
      setTimeout(fetchWorld, 400);
      return;
    }
    if (e.target.closest('[data-vip-open]')) await action('vip.open');
    else if (e.target.closest('[data-repair-all]')) await action('shop.repair', { all: true });
    else if (e.target.closest('[data-npc-close]')) await action('npc.close');
  });
  itemBody.addEventListener('dragstart', (e) => {
    const slot = e.target.closest('.ko-slot[data-store]');
    if (!slot) return;
    items.drag = { store: slot.dataset.store, index: Number(slot.dataset.index) };
    e.dataTransfer.effectAllowed = 'move';
    e.dataTransfer.setData('text/plain', 'item');
  });
  itemBody.addEventListener('dragend', () => { items.drag = null; });
  itemBody.addEventListener('dragover', (e) => {
    if (items.drag && e.target.closest('.ko-slot[data-store], [data-store="shop"]')) e.preventDefault();
  });
  itemBody.addEventListener('drop', (e) => {
    e.preventDefault();
    const from = items.drag;
    items.drag = null;
    if (!from) return;
    const target = e.target.closest('.ko-slot[data-store]');
    if (target) transfer(from.store, from.index, target.dataset.store, Number(target.dataset.index));
    else if (e.target.closest('[data-store="shop"]')) transfer(from.store, from.index, 'shop', 0);
  });

  function showItemsTab(tab) {
    items.tab = tab;
    document.querySelectorAll('#itemTabs button').forEach((x) => x.classList.toggle('active', x.dataset.tab === tab));
    renderItems();
  }
  $('itemTabs').addEventListener('click', (e) => {
    const b = e.target.closest('button[data-tab]');
    if (b) showItemsTab(b.dataset.tab);
  });

  // ------------------------------------------------------------ Başlat

  function handleMessage(msg) {
    let status = null;
    if (msg.type === 'snapshot') status = msg.managers.find((m) => m.name === managerName)?.status;
    else if (msg.type === 'status' && msg.manager === managerName) status = msg.data;
    else if (msg.type === 'manager' && msg.manager.name === managerName) status = msg.manager.status;
    if (!status) return;
    const wasInGame = state.player?.stage === 'InGame';
    state.player = (status.players || []).find((p) => p.name === playerName) || null;
    renderSummary();
    renderMap();
    if (!wasInGame && state.player?.stage === 'InGame' && !state.settings) loadSettings();
  }

  if (!managerName || !playerName) {
    $('cSub').textContent = 'Adreste manager ve player parametresi gerekli';
    return;
  }
  $('cMarket').href = `/market.html?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`;
  $('cProgress').href = `/progress.html?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`;
  const me = await KO.init('live');
  state.admin = me?.role === 'admin';
  try { state.gameData = await api('GET', '/api/gamedata'); } catch { state.gameData = {}; }
  try { state.buildTemplates = await api('GET', '/api/build-templates'); } catch { state.buildTemplates = { stats: [], skills: [] }; }
  const socket = KO.socket({
    onMessage: handleMessage,
    onState: (online) => {
      const el = $('navExtra');
      el.textContent = online ? 'Canlı' : 'Bağlantı yok';
      el.className = online ? 'conn conn-on' : 'conn conn-off';
    },
  });
  pollWorld();
  pollItems();
})();
