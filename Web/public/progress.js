'use strict';

// İlerleme: görevler (sayaçlar, teslim / bırak), başarımlar (ödül, süreli başarım), unvanlar (kapak / yetenek), dönüşüm
// (DisguiseRing) ve klan simgesi. Durumlar Manager player.world -> progress'ten, adlar / hedefler Data.db'den (/api/progress/*).

(async () => {
  const { $, escapeHtml, toast, api } = KO;
  const params = new URLSearchParams(location.search);
  const managerName = params.get('manager') || '';
  const playerName = params.get('player') || '';

  const state = {
    player: null,
    world: null,
    inventory: [],
    tab: 'quests',
    search: '',
    questInfo: new Map(), // görev -> Data.db bilgisi (null: verisi yok)
    questFetching: false,
    achievements: null,   // { achievements, titles }
    disguises: null,
    achFilter: 'all',
    achCategory: 0,
    titlesOnlyOpen: true,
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
  const searched = (...texts) => !state.search.trim() || texts.some((t) => fold(t).includes(fold(state.search).trim()));
  const progress = () => state.world?.progress || null;
  const num = (v) => Number(v || 0).toLocaleString('tr-TR');
  const markUrl = (clan, version) => `/api/clanmark/${encodeURIComponent(managerName)}/${encodeURIComponent(playerName)}/${clan}/${version}`;

  function titleName(id) {
    if (!id) return '';
    return state.achievements?.titles.find((t) => t.id === id)?.name || `#${id}`;
  }

  // ------------------------------------------------------------ Başlık

  function renderIdent() {
    const p = progress();
    const info = state.player?.info || {};
    const clan = p?.clan;
    const marked = clan && clan.id > 0 && clan.markVersion > 0 && (p.clanMarks || []).some((m) => m.clanId === clan.id && m.version === clan.markVersion);
    $('pgIdent').innerHTML = `${marked ? `<img class="pg-mark" alt="" src="${markUrl(clan.id, clan.markVersion)}">` : ''}
      <b>${escapeHtml(info.characterName || playerName)}</b>
      ${clan?.name ? `<span class="muted">[${escapeHtml(clan.name)}]</span>` : ''}
      ${p?.titles?.cover ? `<span class="pg-title-tag" title="Kapak unvanı">${escapeHtml(titleName(p.titles.cover))}</span>` : ''}
      ${p?.titles?.ability ? `<span class="pg-title-tag ability" title="Yetenek unvanı">${escapeHtml(titleName(p.titles.ability))}</span>` : ''}`;
    const result = p && ({ quests: p.questResult, achievements: p.achievementResult, titles: p.titleResult, transform: p.transform?.result }[state.tab]);
    $('pgStatus').textContent = result || '';
  }

  // ------------------------------------------------------------ Görevler

  const QUEST_STATUS = { 1: 'Etkin', 2: 'Tamamlandı', 3: 'Teslime hazır' };

  async function fetchQuestInfo() {
    const p = progress();
    const world = state.player?.world || {};
    if (!p || state.questFetching) return;
    const missing = p.quests.map((q) => q.id).filter((id) => !state.questInfo.has(id));
    if (!missing.length) return;
    state.questFetching = true;
    try {
      for (let i = 0; i < missing.length; i += 400) {
        const ids = missing.slice(i, i + 400);
        const profile = (world.isKo1298 || world.navigation?.profile === 'ko_1298') ? '&profile=ko_1298' : '';
        const data = await api('GET', `/api/progress/quests?ids=${ids.join(',')}&classId=${world.classId || 0}&nation=${world.nation || 0}${profile}`);
        for (const id of ids) state.questInfo.set(id, data[id] || null);
      }
    } catch (err) {
      toast(err.message, true);
    } finally {
      state.questFetching = false;
      state.key = '';
    }
  }

  function questDone(q, info) {
    return info && info.kills.length > 0 && info.kills.every((k) => (q.counters[k.index] || 0) >= k.count);
  }

  function questCard(q) {
    const info = state.questInfo.get(q.id);
    const title = info?.title || `Görev ${q.id}`;
    const active = q.status === 1 || q.status === 3;
    const kills = (info?.kills || []).map((k) => {
      const have = q.counters[k.index] || 0;
      return `<div class="pg-goal ${have >= k.count ? 'done' : ''}"><span>${escapeHtml(k.names.join(' / '))}</span><b>${have} / ${k.count}</b></div>`;
    }).join('');
    const items = (info?.items || []).map((x) => `<div class="pg-goal"><span>${escapeHtml(x.name)}</span><b>× ${num(x.count)}</b></div>`).join('');
    const rewards = (info?.rewards || []).map((x) => `${escapeHtml(x.name)}${x.count > 1 ? ` × ${num(x.count)}` : ''}`).join(', ');
    const ready = q.status === 3 || questDone(q, info);
    return `<div class="pg-card ${q.status === 2 ? 'muted-card' : ''}">
      <div class="pg-card-head">
        <span class="pg-name">${escapeHtml(title)}</span>
        <span class="pg-badge s${q.status}">${QUEST_STATUS[q.status] || `Durum ${q.status}`}</span>
        ${info?.minLevel ? `<span class="pg-meta">Sv. ${info.minLevel}${info.maxLevel && info.maxLevel < 100 ? `–${info.maxLevel}` : '+'}</span>` : ''}
        ${info?.npc ? `<span class="pg-meta">${escapeHtml(info.npc)}</span>` : ''}
        <span class="pg-fill"></span>
        ${active ? `<button class="cp-btn" data-complete="${q.id}" ${ready ? '' : 'disabled title="Hedefler tamamlanmadı"'}>Teslim et</button>
          <button class="cp-btn danger" data-cancel="${q.id}">Bırak</button>` : ''}
      </div>
      ${info && active ? `<div class="pg-desc">${escapeHtml(info.accepted || info.available)}</div>` : ''}
      ${active && (kills || items) ? `<div class="pg-goals">${kills}${items}</div>` : ''}
      ${active && rewards ? `<div class="pg-meta">Ödül: ${rewards}</div>` : ''}
      ${info === null ? '<div class="pg-meta">Data.db\'de bu sınıf / ulus için görev satırı yok</div>' : ''}
    </div>`;
  }

  function renderQuests(box) {
    const p = progress();
    if (!p?.questsKnown && !p?.quests?.length) {
      box.innerHTML = '<div class="pg-empty">Görev listesi henüz gelmedi (oyuna girişte sunucu gönderir)</div>';
      return;
    }
    fetchQuestInfo();
    const list = p.quests.filter((q) => searched(state.questInfo.get(q.id)?.title, q.id));
    const groups = [
      ['Teslime hazır', list.filter((q) => q.status === 3)],
      ['Etkin görevler', list.filter((q) => q.status === 1)],
      ['Tamamlanan görevler', list.filter((q) => q.status === 2)],
      ['Diğer', list.filter((q) => ![1, 2, 3].includes(q.status))],
    ].filter(([, rows]) => rows.length);
    if (!groups.length) {
      box.innerHTML = '<div class="pg-empty">Aramaya uyan görev yok</div>';
      return;
    }
    box.innerHTML = groups.map(([label, rows]) => `<details class="pg-group" ${label === 'Tamamlanan görevler' ? '' : 'open'}>
      <summary>${label} <span class="muted">(${rows.length})</span></summary>
      ${rows.map(questCard).join('')}
    </details>`).join('');
  }

  // ------------------------------------------------------------ Başarımlar

  function achState(a) {
    const raw = progress()?.achievements?.[a.id];
    if (!raw) return { known: false, status: 0, c: [0, 0] };
    return { known: true, status: raw[0], c: [raw[1], raw[2]] };
  }

  function achLabel(s) {
    if (!s.known) return ['Bilinmiyor', 'unknown'];
    if (s.status === 4) return ['Ödül alınabilir', 'claim'];
    if (s.status > 4) return ['Tamamlandı', 'done'];
    return ['Devam ediyor', 'progress'];
  }

  function renderAchievements(box) {
    const data = state.achievements;
    if (!data) {
      box.innerHTML = '<div class="pg-empty">Başarım verisi yükleniyor…</div>';
      return;
    }
    const p = progress();
    const categories = [...new Map(data.achievements.map((a) => [a.category, a.categoryName || `Kategori ${a.category}`])).entries()];
    const rows = data.achievements.map((a) => ({ a, s: achState(a) })).filter(({ a, s }) => {
      if (state.achCategory && a.category !== state.achCategory) return false;
      if (state.achFilter === 'claim' && !(s.known && s.status === 4)) return false;
      if (state.achFilter === 'done' && !(s.known && s.status > 4)) return false;
      if (state.achFilter === 'progress' && !(s.known && s.status < 4)) return false;
      return searched(a.title, a.description, a.rewardName);
    });
    const done = data.achievements.filter((a) => achState(a).status > 3).length;
    const claimable = data.achievements.filter((a) => achState(a).status === 4).length;
    box.innerHTML = `<div class="pg-filters">
        <select id="pgAchFilter" class="cp-input">
          ${[['all', 'Hepsi'], ['claim', `Ödül alınabilir (${claimable})`], ['progress', 'Devam eden'], ['done', 'Tamamlanan']]
            .map(([v, l]) => `<option value="${v}" ${state.achFilter === v ? 'selected' : ''}>${l}</option>`).join('')}
        </select>
        <select id="pgAchCategory" class="cp-input">
          <option value="0">Tüm kategoriler</option>
          ${categories.map(([v, l]) => `<option value="${v}" ${state.achCategory === v ? 'selected' : ''}>${escapeHtml(l)}</option>`).join('')}
        </select>
        <span class="pg-meta">${done} / ${data.achievements.length} tamamlandı${p?.achievementsPending ? ` · ${p.achievementsPending} başarımın durumu isteniyor` : ''}</span>
        <span class="pg-fill"></span>
        <button class="cp-btn" data-refresh>Yenile</button>
      </div>
      <div class="pg-grid">${rows.map(({ a, s }) => {
        const [label, cls] = achLabel(s);
        const goals = a.goals.map((g, i) => (g > 0 ? `<b>${num(Math.min(s.c[i], g))} / ${num(g)}</b>` : '')).filter(Boolean).join(' · ');
        return `<div class="pg-card ${cls === 'done' ? 'done-card' : ''}">
          <div class="pg-card-head">
            <span class="pg-name">${escapeHtml(a.title)}</span>
            <span class="pg-badge ${cls}">${label}</span>
            <span class="pg-fill"></span>
            <span class="pg-meta">${escapeHtml(a.categoryName)} · ${a.score} puan</span>
          </div>
          <div class="pg-desc">${escapeHtml(a.description)}</div>
          <div class="pg-card-foot">
            ${goals && s.known && s.status < 4 ? `<span class="pg-meta">İlerleme ${goals}</span>` : ''}
            ${a.rewardItemId ? `<span class="pg-meta">Ödül: ${escapeHtml(a.rewardName || `#${a.rewardItemId}`)}${a.rewardCount > 1 ? ` × ${a.rewardCount}` : ''}</span>` : ''}
            ${a.timed ? `<span class="pg-meta">Süreli${a.duration ? ` (${a.duration} sn)` : ''}</span>` : ''}
            <span class="pg-fill"></span>
            ${s.status === 4 ? `<button class="cp-btn" data-claim="${a.id}">Ödülü al</button>` : ''}
            ${a.timed && s.known && s.status < 4 ? `<button class="cp-btn" data-timed="${a.id}" data-start="1">Başlat</button>
              <button class="cp-btn" data-timed="${a.id}" data-start="0">İptal</button>` : ''}
          </div>
        </div>`;
      }).join('') || '<div class="pg-empty">Filtreye uyan başarım yok</div>'}</div>`;
  }

  // ------------------------------------------------------------ Unvanlar

  function renderTitles(box) {
    const data = state.achievements;
    if (!data) {
      box.innerHTML = '<div class="pg-empty">Unvan verisi yükleniyor…</div>';
      return;
    }
    const current = progress()?.titles || {};
    const rows = data.titles.map((t) => {
      const s = achState({ id: t.achievementId });
      return { t, open: s.known && s.status > 3 };
    }).filter(({ t, open }) => (!state.titlesOnlyOpen || open || t.id === current.cover || t.id === current.ability)
      && searched(t.name, t.achievement, t.requirement, ...t.bonuses));
    box.innerHTML = `<div class="pg-filters">
        <span class="pg-meta">Kapak: <b>${escapeHtml(titleName(current.cover) || 'yok')}</b></span>
        ${current.cover ? '<button class="cp-btn" data-title-reset="cover">Kaldır</button>' : ''}
        <span class="pg-meta">Yetenek: <b>${escapeHtml(titleName(current.ability) || 'yok')}</b></span>
        ${current.ability ? '<button class="cp-btn" data-title-reset="ability">Kaldır</button>' : ''}
        <span class="pg-fill"></span>
        <label class="pg-meta"><input type="checkbox" id="pgOnlyOpen" ${state.titlesOnlyOpen ? 'checked' : ''}> Yalnız açık unvanlar</label>
      </div>
      <div class="pg-grid">${rows.map(({ t, open }) => `<div class="pg-card ${open ? '' : 'muted-card'}">
          <div class="pg-card-head">
            <span class="pg-name">${escapeHtml(t.name)}</span>
            ${t.id === current.cover ? '<span class="pg-badge done">Kapak</span>' : ''}
            ${t.id === current.ability ? '<span class="pg-badge claim">Yetenek</span>' : ''}
            <span class="pg-fill"></span>
            ${open ? `<button class="cp-btn" data-title="${t.id}" data-kind="cover">Kapak yap</button>
              <button class="cp-btn" data-title="${t.id}" data-kind="ability">Yetenek yap</button>` : '<span class="pg-meta">Kilitli</span>'}
          </div>
          <div class="pg-desc">Başarım: ${escapeHtml(t.achievement)} — ${escapeHtml(t.requirement)}</div>
          ${t.bonuses.length ? `<div class="pg-bonus">${t.bonuses.map((b) => `<span>${escapeHtml(b)}</span>`).join('')}</div>` : ''}
        </div>`).join('') || '<div class="pg-empty">Gösterilecek unvan yok (başarımların durumu gelmemiş olabilir)</div>'}</div>`;
  }

  // ------------------------------------------------------------ Dönüşüm

  function renderTransform(box) {
    if (!state.disguises) {
      box.innerHTML = '<div class="pg-empty">Dönüşüm verisi yükleniyor…</div>';
      return;
    }
    const current = state.world?.transform;
    const auto = progress()?.transform?.auto || 0;
    const level = state.player?.world?.level || 0;
    const owned = new Set([...state.inventory, ...(state.equipment || [])].filter((x) => x && x.count > 0).map((x) => x.id));
    const rows = state.disguises.filter((d) => searched(d.name, d.itemName, d.description));
    box.innerHTML = `<div class="pg-filters">
        <span class="pg-meta">Şu an: <b>${current ? `${escapeHtml(current.name)}${current.remaining >= 0 ? ` (${Math.floor(current.remaining / 60)} dk ${current.remaining % 60} sn)` : ''}` : 'dönüşmemiş'}</b></span>
        <span class="pg-fill"></span>
        <span class="pg-meta">Otomatik dönüşüm:</span>
        <select id="pgAuto" class="cp-input">
          <option value="0">Kapalı</option>
          ${state.disguises.map((d) => `<option value="${d.id}" ${auto === d.id ? 'selected' : ''}>${escapeHtml(d.name)} · ${escapeHtml(d.itemName)}</option>`).join('')}
        </select>
      </div>
      <table class="pg-table">
        <thead><tr><th>Dönüşüm</th><th>Seviye</th><th>Eşya</th><th>Not</th><th></th></tr></thead>
        <tbody>${rows.map((d) => {
          const usable = level >= d.level && owned.has(d.itemId);
          return `<tr class="${usable ? '' : 'pg-dim'}">
            <td>${escapeHtml(d.name)}</td>
            <td class="num">${d.level}</td>
            <td>${escapeHtml(d.itemName || `#${d.itemId}`)} ${owned.has(d.itemId) ? '' : '<span class="muted small">(yok)</span>'}</td>
            <td class="muted small">${escapeHtml(d.description)}</td>
            <td><button class="cp-btn" data-transform="${d.id}" ${usable ? '' : 'disabled'}>Dönüş</button></td>
          </tr>`;
        }).join('')}</tbody>
      </table>
      <div class="pg-meta">Dönüşüm skill'i ayrıca tükettiği parşömeni (Data.db consumed_item) ister; eksikse Manager nedenini yazar.
        Otomatik dönüşüm, dönüşüm bitince seçili kaydı yeniden kullanır; art arda 3 başarısızlıkta kapanır.</div>`;
  }

  // ------------------------------------------------------------ Çizim / yoklama

  function renderAll() {
    document.querySelectorAll('#pgTabs button').forEach((b) => b.classList.toggle('active', b.dataset.tab === state.tab));
    renderIdent();
    const box = $('pgBody');
    if (state.player?.stage !== 'InGame') {
      box.innerHTML = '<div class="pg-empty">Karakter oyunda değil</div>';
      return;
    }
    if (!progress()) {
      box.innerHTML = '<div class="pg-empty">Manager ilerleme verisi göndermiyor: Manager süreçleri sayfasında Güncelle</div>';
      return;
    }
    ({ quests: renderQuests, achievements: renderAchievements, titles: renderTitles, transform: renderTransform })[state.tab](box);
  }

  async function loadStatic() {
    try {
      if (!state.achievements) state.achievements = await api('GET', '/api/progress/achievements');
      const p1298 = (state.player?.world?.isKo1298 || state.player?.world?.navigation?.profile === 'ko_1298') ? 'ko_1298' : '';
      if (!state.disguises || state.disguisesProfile !== p1298) {
        state.disguisesProfile = p1298;
        state.disguises = await api('GET', `/api/progress/disguises${p1298 ? '?profile=ko_1298' : ''}`);
      }
    } catch (err) {
      toast(err.message, true);
    }
    state.key = '';
  }

  async function poll() {
    try {
      if (state.player?.stage !== 'InGame') {
        if (state.key !== 'offline') {
          state.key = 'offline';
          renderAll();
        }
      } else if (!document.hidden || !state.world) {
        const result = await socket.command(managerName, 'player.world', { name: playerName });
        if (result.ok) state.world = result.data;
        if (state.tab === 'transform') {
          const details = await socket.command(managerName, 'player.details', { name: playerName });
          if (details.ok) {
            state.inventory = details.data.info?.inventory || [];
            state.equipment = details.data.info?.equipment || [];
          }
        }
        const key = JSON.stringify([state.world?.progress, state.world?.transform, state.tab, state.search, state.achFilter, state.achCategory,
          state.titlesOnlyOpen, state.questInfo.size, !!state.achievements, !!state.disguises, state.inventory.length, state.player?.world?.level]);
        const choosing = document.activeElement?.tagName === 'SELECT';
        if (key !== state.key && !choosing) {
          state.key = key;
          renderAll();
        }
      }
    } catch (err) {
      console.warn('[ilerleme]', err); // bağlantı yokken sonraki turda yeniden denenir
    }
    setTimeout(poll, 1000);
  }

  // ------------------------------------------------------------ Olaylar

  $('pgTabs').addEventListener('click', (e) => {
    const b = e.target.closest('[data-tab]');
    if (!b) return;
    state.tab = b.dataset.tab;
    state.key = '';
    renderAll();
  });
  $('pgSearch').addEventListener('input', (e) => {
    state.search = e.target.value;
    state.key = '';
    renderAll();
  });
  $('pgBody').addEventListener('change', async (e) => {
    const t = e.target;
    if (t.id === 'pgAchFilter') state.achFilter = t.value;
    else if (t.id === 'pgAchCategory') state.achCategory = Number(t.value);
    else if (t.id === 'pgOnlyOpen') state.titlesOnlyOpen = t.checked;
    else if (t.id === 'pgAuto') await action('transform.auto', { id: Number(t.value) });
    else return;
    t.blur();
    state.key = '';
    renderAll();
  });
  $('pgBody').addEventListener('click', async (e) => {
    const t = e.target.closest('button');
    if (!t || t.disabled) return;
    const d = t.dataset;
    if (d.complete) {
      if (await action('quest.complete', { questId: Number(d.complete) })) toast('Teslim isteği gönderildi');
    } else if (d.cancel) {
      const title = state.questInfo.get(Number(d.cancel))?.title || `Görev ${d.cancel}`;
      if (await KO.confirm(`"${title}" bırakılacak; ilerlemesi silinir.`, { title: 'Görevi bırak', confirmText: 'Bırak', danger: true })) {
        await action('quest.cancel', { questId: Number(d.cancel) });
      }
    } else if (t.hasAttribute('data-refresh')) {
      await action('achievement.refresh');
    } else if (d.claim) {
      await action('achievement.claim', { id: Number(d.claim) });
    } else if (d.timed) {
      await action('achievement.timed', { id: Number(d.timed), start: d.start === '1' });
    } else if (d.title) {
      await action('title.set', { kind: d.kind, titleId: Number(d.title) });
    } else if (d.titleReset) {
      await action('title.set', { kind: d.titleReset, titleId: 0 });
    } else if (d.transform) {
      if (await action('player.transform', { id: Number(d.transform) })) toast('Dönüşüm istendi');
    }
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
    $('pgTitle').textContent = `${info.characterName || playerName} · İlerleme`;
    $('pgManager').textContent = `${managerName} · ${playerName}`;
    $('pgSub').textContent = state.player ? (state.player.stage === 'InGame' ? `${info.zone || ''}` : 'Karakter oyunda değil') : 'Karakter bu Manager\'da yüklü değil';
  }

  if (!managerName || !playerName) {
    $('pgSub').textContent = 'Adreste manager ve player parametresi gerekli';
    return;
  }
  $('pgBack').href = `/character.html?manager=${encodeURIComponent(managerName)}&player=${encodeURIComponent(playerName)}`;
  await KO.init('live');
  const socket = KO.socket({
    onMessage: handleMessage,
    onState: (online) => {
      const el = $('navExtra');
      el.textContent = online ? 'Canlı' : 'Bağlantı yok';
      el.className = online ? 'conn conn-on' : 'conn conn-off';
    },
  });
  loadStatic();
  poll();
})();
