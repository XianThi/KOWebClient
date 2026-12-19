'use strict';

(async () => {
  const { $, api, escapeHtml, formatDate, toast, confirm, modal } = KO;
  const STORAGE_KEY = 'ko-templates-selected';

  const STEP_LABELS = {
    move: 'Koordinata Yürü',
    gate_warp: 'Gate / Işınlan',
    npc_talk: 'NPC ile Konuş',
    dialog_select: 'Diyalog Seç',
    dialog_close: 'Diyalogu Kapat',
    shop_buy: 'Dükkandan Al',
    shop_sell: 'Dükkana Sat',
    shop_repair: 'Tamir Et',
    bank_deposit: 'Bankaya Yatır',
    bank_withdraw: 'Bankadan Çek',
    market_buy_under: 'Pazardan Ucuza Al',
    trade_give: 'P2P Takas Ver',
    use_item: 'Eşya Kullan',
    stat_point: 'Stat Puanı',
    skill_point: 'Skill Puanı',
    auto_skills: 'Açık Skilleri Diz',
    town: 'Kasabaya Dön (Town)',
    sit: 'Otur / Kalk',
    wait: 'Bekle',
    assistant: 'Bot Başlat / Durdur',
    party_join: 'Partiye Katıl',
    branch: 'Dallanma (if/else → Alt Şablon)',
  };

  const OPS = [
    ['==', '== (Eşit)'],
    ['!=', '!= (Eşit Değil)'],
    ['>=', '>= (Büyük/Eşit)'],
    ['>', '> (Büyük)'],
    ['<=', '<= (Küçük/Eşit)'],
    ['<', '< (Küçük)'],
    ['contains', 'İçerir'],
    ['not_contains', 'İçermez'],
    ['in', 'Listede (a,b)'],
    ['not_in', 'Listede Değil'],
  ];

  const PRESETS = {
    skill_open: {
      name: 'Moradon Skill Açma (Örnek)',
      description: 'Seviye >= 10 ve Moradon (Zone 21) içindeyse Skill NPC\'sine yürüyüp diyalog açar',
      profile: 'any',
      botPolicy: 'pause_resume',
      priority: 60,
      preconditions: {
        logic: 'AND',
        rules: [
          { field: 'level', op: '>=', value: 10 },
          { field: 'zone', op: '==', value: 21 },
        ],
      },
      steps: [
        { type: 'npc_talk', label: 'Skill NPC ile konuş', params: { npcName: 'Kaishan', zone: 21 }, onFail: 'retry', retries: 2, timeoutMs: 25000 },
        { type: 'dialog_select', label: 'Skill menüsünü seç', params: { textContains: 'Skill', fallbackIndex: 0 }, onFail: 'stop', timeoutMs: 10000 },
      ],
    },
    market_snipe: {
      name: 'Pazardan Ucuza Alım (Örnek)',
      description: 'Üzerinde yeterli Noah varsa vitrindeki ucuz eşyayı bütçe koruyarak satın alır',
      profile: 'any',
      botPolicy: 'pause_resume',
      priority: 80,
      preconditions: {
        logic: 'AND',
        rules: [
          { field: 'zone', op: '==', value: 21 },
          { field: 'gold', op: '>=', value: 5000000 },
          { field: 'invFree', op: '>=', value: 1 },
        ],
      },
      steps: [
        {
          type: 'market_buy_under',
          label: 'Ucuz eşya tara ve al',
          params: { itemId: 379021000, maxPrice: 2500000, maxCount: 1, minGoldReserve: 1000000, scanMode: 'vitrine' },
          onFail: 'stop',
          timeoutMs: 45000,
        },
      ],
    },
    priest_branch: {
      name: 'Drop Sonrası Priest / Banka Dallanma (Örnek)',
      description: 'Priest ise eşyayı P2P takasla lidere verir, değilse bankaya yatırır',
      profile: 'any',
      botPolicy: 'pause_resume',
      priority: 75,
      preconditions: { logic: 'AND', rules: [{ field: 'stage', op: '==', value: 'InGame' }] },
      steps: [
        {
          type: 'trade_give',
          label: 'Priest ise hedef karaktere ver',
          condition: { logic: 'AND', rules: [{ field: 'classGroup', op: '==', value: 'priest' }] },
          onConditionFalse: 'skip',
          params: { targetCharacter: 'LiderKarakter', itemId: 379021000, count: 1, coins: 0 },
          onFail: 'stop',
          timeoutMs: 45000,
        },
        {
          type: 'bank_deposit',
          label: 'Priest değilse bankaya bırak',
          condition: { logic: 'AND', rules: [{ field: 'classGroup', op: '!=', value: 'priest' }] },
          onConditionFalse: 'skip',
          params: { npcName: 'Inn', itemId: 379021000, count: 1, coins: 0 },
          onFail: 'stop',
          timeoutMs: 35000,
        },
      ],
    },
  };

  const state = {
    templates: [],
    fields: {},
    groups: [],
    players: [],
    runs: [],
    triggers: [],
    eventTypes: {},
    activeTab: 'editor', // editor | triggers
    selectedId: localStorage.getItem(STORAGE_KEY) || '',
    draft: null,
  };

  await KO.init('templates');

  const navExtra = $('navExtra');
  const connBadge = document.createElement('span');
  connBadge.className = 'conn conn-off';
  connBadge.textContent = 'Bağlanıyor…';
  navExtra.appendChild(connBadge);

  KO.socket({
    onState(online) {
      connBadge.className = `conn ${online ? 'conn-on' : 'conn-off'}`;
      connBadge.textContent = online ? 'Canlı' : 'Bağlantı koptu';
    },
    onMessage(msg) {
      if (msg.type === 'template.run' && msg.run) {
        const idx = state.runs.findIndex((r) => r.id === msg.run.id);
        if (idx >= 0) state.runs[idx] = msg.run;
        else state.runs.unshift(msg.run);
        state.runs = state.runs.slice(0, 80);
        renderRuns();
      } else if (msg.type === 'trigger.fired') {
        toast(`Tetikleyici çalıştı: ${msg.triggerName} → ${msg.characterName}`, 'ok');
        loadAll(true);
      }
    },
  });

  // ------------------------------------------------------------------ Veri yükleme

  async function loadAll(keepDraft = false) {
    try {
      const [tplData, grpData, trigData] = await Promise.all([
        api('GET', '/api/templates'),
        api('GET', '/api/groups'),
        api('GET', '/api/triggers').catch(() => ({ triggers: [], eventTypes: {} })),
      ]);
      state.templates = tplData.templates || [];
      state.fields = tplData.fields || {};
      state.runs = tplData.runs || [];
      state.groups = grpData.groups || [];
      state.players = grpData.players || [];
      state.triggers = trigData.triggers || [];
      state.eventTypes = trigData.eventTypes || {};

      if (!state.templates.some((t) => t.id === state.selectedId)) {
        state.selectedId = state.templates[0]?.id || '';
        localStorage.setItem(STORAGE_KEY, state.selectedId);
      }
      if (!keepDraft) {
        const cur = state.templates.find((t) => t.id === state.selectedId);
        state.draft = cur ? structuredClone(cur) : null;
      }
      render();
    } catch (err) {
      toast(err.message, 'error');
    }
  }

  function selectTemplate(id) {
    state.selectedId = id;
    localStorage.setItem(STORAGE_KEY, id);
    const cur = state.templates.find((t) => t.id === id);
    state.draft = cur ? structuredClone(cur) : null;
    $('dryRunBox').hidden = true;
    render();
  }

  // ------------------------------------------------------------------ Koşul Editörü (Recursive VE / VEYA)

  function ensureCond(obj) {
    if (!obj || typeof obj !== 'object') return { logic: 'AND', rules: [] };
    if (!Array.isArray(obj.rules)) obj.rules = [];
    if (obj.logic !== 'OR') obj.logic = 'AND';
    return obj;
  }

  function renderConditionEditor(container, groupObj, onChange, depth = 0) {
    const group = ensureCond(groupObj);
    const box = document.createElement('div');
    box.className = `cond-box${depth > 0 ? ' nested' : ''}`;

    const head = document.createElement('div');
    head.className = 'cond-head';
    head.innerHTML = `
      <div class="inline-form" style="gap:8px">
        <span class="small muted">Eşleşme:</span>
        <select data-logic style="padding:3px 8px;font-size:12px">
          <option value="AND" ${group.logic === 'AND' ? 'selected' : ''}>VE (Hepsi sağlanmalı)</option>
          <option value="OR" ${group.logic === 'OR' ? 'selected' : ''}>VEYA (Herhangi biri)</option>
        </select>
      </div>
      <div class="inline-form" style="gap:6px">
        <button type="button" class="btn btn-sm" data-add-rule>+ Kural</button>
        ${depth < 3 ? '<button type="button" class="btn btn-sm" data-add-group>+ Alt Grup</button>' : ''}
        ${depth > 0 ? '<button type="button" class="btn btn-sm btn-danger" data-del-self>Grubu Sil</button>' : ''}
      </div>`;
    box.appendChild(head);

    head.querySelector('[data-logic]').addEventListener('change', (e) => {
      group.logic = e.target.value;
      onChange();
    });
    head.querySelector('[data-add-rule]').addEventListener('click', () => {
      group.rules.push({ field: 'level', op: '>=', value: 10 });
      onChange(true);
    });
    head.querySelector('[data-add-group]')?.addEventListener('click', () => {
      group.rules.push({ logic: group.logic === 'AND' ? 'OR' : 'AND', rules: [{ field: 'classGroup', op: '==', value: 'priest' }] });
      onChange(true);
    });

    if (!group.rules.length) {
      const empty = document.createElement('div');
      empty.className = 'hint';
      empty.textContent = 'Kural yok (her zaman geçer). "+ Kural" ile kısıt ekleyin.';
      box.appendChild(empty);
    }

    const fieldOpts = Object.entries(state.fields)
      .map(([k, m]) => `<option value="${escapeHtml(k)}">${escapeHtml(m.label)} (${escapeHtml(k)})</option>`)
      .join('');

    group.rules.forEach((rule, idx) => {
      if (Array.isArray(rule.rules)) {
        const subWrap = document.createElement('div');
        renderConditionEditor(subWrap, rule, (rerender) => {
          onChange(rerender);
        }, depth + 1);
        subWrap.querySelector('[data-del-self]')?.addEventListener('click', () => {
          group.rules.splice(idx, 1);
          onChange(true);
        });
        box.appendChild(subWrap);
        return;
      }

      const row = document.createElement('div');
      row.className = 'cond-rule';
      const needsParam = rule.field === 'itemCount';
      row.innerHTML = `
        <select data-f>${fieldOpts}</select>
        <select data-op>${OPS.map(([v, l]) => `<option value="${v}">${l}</option>`).join('')}</select>
        <input data-param type="text" placeholder="${needsParam ? 'ItemID' : '—'}" value="${escapeHtml(rule.param ?? '')}" ${needsParam ? '' : 'disabled'}>
        <input data-val type="text" placeholder="Değer" value="${escapeHtml(rule.value ?? '')}">
        <button type="button" class="btn btn-sm btn-danger" data-del>×</button>`;
      row.querySelector('[data-f]').value = rule.field || 'level';
      row.querySelector('[data-op]').value = rule.op || '==';

      row.querySelector('[data-f]').addEventListener('change', (e) => {
        rule.field = e.target.value;
        if (rule.field !== 'itemCount') delete rule.param;
        onChange(true);
      });
      row.querySelector('[data-op]').addEventListener('change', (e) => { rule.op = e.target.value; onChange(); });
      row.querySelector('[data-param]').addEventListener('input', (e) => { rule.param = e.target.value.trim(); onChange(); });
      row.querySelector('[data-val]').addEventListener('input', (e) => { rule.value = e.target.value; onChange(); });
      row.querySelector('[data-del]').addEventListener('click', () => { group.rules.splice(idx, 1); onChange(true); });
      box.appendChild(row);
    });

    container.innerHTML = '';
    container.appendChild(box);
  }

  // ------------------------------------------------------------------ Adım Parametre Editörü

  function stepParamFields(step) {
    const p = step.params || (step.params = {});
    const otherTemplates = state.templates
      .filter((t) => t.id !== state.draft?.id)
      .map((t) => `<option value="${escapeHtml(t.id)}">${escapeHtml(t.name)}</option>`)
      .join('');

    const field = (key, label, type = 'text', placeholder = '') => `
      <label class="field">${label}
        <input data-p="${key}" type="${type}" value="${escapeHtml(p[key] ?? '')}" placeholder="${escapeHtml(placeholder)}">
      </label>`;

    switch (step.type) {
      case 'move':
        return field('x', 'X Koordinatı', 'number', '815') + field('z', 'Z Koordinatı', 'number', '540') +
          field('zone', 'Beklenen Zone (ops.)', 'number', '21') + field('tolerance', 'Varış Mesafesi (m)', 'number', '3');
      case 'gate_warp':
        return field('gateId', 'Gate ID (boş: en yakın)', 'number', '') + field('warpId', 'Warp ID (ops.)', 'number', '') +
          field('warpName', 'Hedef Adı (ops.)', 'text', 'Eslant') + field('expectedZone', 'Beklenen Zone', 'number', '');
      case 'npc_talk':
        return field('npcSsid', 'NPC SSID (ops.)', 'number', '') + field('npcName', 'NPC Adı (içerir)', 'text', 'Kaishan') +
          field('zone', 'Bölge ID', 'number', '21') + field('nearX', 'Yakın X (ops.)', 'number', '') + field('nearZ', 'Yakın Z (ops.)', 'number', '');
      case 'dialog_select':
        return field('menuId', 'Menü ID (öncelikli)', 'number', '') + field('textContains', 'Metin İçerir', 'text', 'Skill') +
          field('fallbackIndex', 'Yedek Sıra No (0..9)', 'number', '0');
      case 'dialog_close':
        return '<div class="hint">Açık NPC diyalog penceresini kapatır.</div>';
      case 'shop_buy':
        return field('npcName', 'NPC Adı (ops.)', 'text', 'Sundries') + field('npcSsid', 'NPC SSID (ops.)', 'number', '') +
          field('itemId', 'Eşya ID', 'number', '') + field('count', 'Adet', 'number', '1');
      case 'shop_sell':
        return field('npcName', 'NPC Adı (ops.)', 'text', 'Sundries') + field('itemId', 'Eşya ID', 'number', '') +
          field('slot', 'veya Yuva (0-27)', 'number', '') + field('count', 'Adet (boş: tümü)', 'number', '');
      case 'shop_repair':
        return field('npcName', 'NPC Adı (ops.)', 'text', 'Sundries') + `
          <label class="check"><input type="checkbox" data-pbool="includeInventory" ${p.includeInventory ? 'checked' : ''}> Envanteri de tamir et</label>`;
      case 'bank_deposit':
      case 'bank_withdraw':
        return field('npcName', 'Banka NPC (ops.)', 'text', 'Inn') + field('itemId', 'Eşya ID (ops.)', 'number', '') +
          field('count', 'Adet (boş: tümü)', 'number', '') + field('coins', 'Noah (ops.)', 'number', '0');
      case 'market_buy_under':
        return field('itemId', 'Eşya ID', 'number', '379021000') + field('maxPrice', 'Maks. Birim Fiyat (Noah)', 'number', '2500000') +
          field('maxCount', 'Maks. Adet', 'number', '1') + field('minGoldReserve', 'Kasa Rezervi (min Noah)', 'number', '1000000') + `
          <label class="field">Tarama Modu
            <select data-p="scanMode">
              <option value="vitrine" ${p.scanMode !== 'all' ? 'selected' : ''}>Vitrinde görünenler (hızlı)</option>
              <option value="all" ${p.scanMode === 'all' ? 'selected' : ''}>Tüm pazarları gez</option>
            </select>
          </label>`;
      case 'trade_give':
        return field('targetCharacter', 'Alıcı Karakter Adı', 'text', 'LiderPriest') + field('itemId', 'Eşya ID (ops.)', 'number', '') +
          field('count', 'Adet (boş: tümü)', 'number', '') + field('coins', 'Verilecek Noah (ops.)', 'number', '0');
      case 'use_item':
        return field('itemId', 'Eşya ID', 'number', '');
      case 'stat_point':
        return `<label class="field">Stat Tipi
          <select data-p="type">
            <option value="1" ${Number(p.type || 1) === 1 ? 'selected' : ''}>1 - STR</option>
            <option value="2" ${Number(p.type) === 2 ? 'selected' : ''}>2 - HP</option>
            <option value="3" ${Number(p.type) === 3 ? 'selected' : ''}>3 - DEX</option>
            <option value="4" ${Number(p.type) === 4 ? 'selected' : ''}>4 - INT</option>
            <option value="5" ${Number(p.type) === 5 ? 'selected' : ''}>5 - MP</option>
          </select>
        </label>` + field('count', 'Puan Adedi', 'number', '1');
      case 'skill_point':
        return `<label class="field">Skill Ağacı
          <select data-p="tree">
            <option value="5" ${Number(p.tree || 5) === 5 ? 'selected' : ''}>5 - 1. Meslek Ağacı</option>
            <option value="6" ${Number(p.tree) === 6 ? 'selected' : ''}>6 - 2. Meslek Ağacı</option>
            <option value="7" ${Number(p.tree) === 7 ? 'selected' : ''}>7 - 3. Meslek Ağacı</option>
            <option value="8" ${Number(p.tree) === 8 ? 'selected' : ''}>8 - Master</option>
          </select>
        </label>` + field('count', 'Puan Adedi', 'number', '1');
      case 'auto_skills':
        return field('trees', 'Ağaçlar (ör: 5,6 · boş: hepsi)', 'text', '')
          + field('maxAttack', 'Max Atak Skill', 'number', '4')
          + `<label class="field">Mod
            <select data-p="mode">
              <option value="replace" ${p.mode !== 'prepend' ? 'selected' : ''}>Listeyi Yenile (replace)</option>
              <option value="prepend" ${p.mode === 'prepend' ? 'selected' : ''}>Başa Ekle (prepend)</option>
            </select>
          </label>`
          + `<div class="inline-form" style="gap:10px;flex-wrap:wrap;grid-column:1/-1">
            <label class="check"><input type="checkbox" data-pbool="attack" ${p.attack !== false ? 'checked' : ''}> Atak</label>
            <label class="check"><input type="checkbox" data-pbool="includeAoe" ${p.includeAoe ? 'checked' : ''}> AoE dahil</label>
            <label class="check"><input type="checkbox" data-pbool="debuff" ${p.debuff ? 'checked' : ''}> DB (Debuff)</label>
            <label class="check"><input type="checkbox" data-pbool="buffs" ${p.buffs ? 'checked' : ''}> Kendi Buff</label>
            <label class="check"><input type="checkbox" data-pbool="party" ${p.party ? 'checked' : ''}> Parti Heal/Buff/Cure</label>
          </div>`;
      case 'town':
        return '<div class="hint">Karakter kasabaya (Town) ışınlanır ve 2.5 sn bekler.</div>';
      case 'sit':
        return `<label class="field">Durum
          <select data-pboolsel="sit">
            <option value="true" ${p.sit !== false ? 'selected' : ''}>Otur</option>
            <option value="false" ${p.sit === false ? 'selected' : ''}>Kalk</option>
          </select>
        </label>`;
      case 'wait':
        return field('ms', 'Bekleme Süresi (ms)', 'number', '2000');
      case 'assistant':
        return `<label class="field">Bot İşlemi
          <select data-p="mode">
            <option value="start" ${p.mode !== 'stop' ? 'selected' : ''}>Botu Başlat</option>
            <option value="stop" ${p.mode === 'stop' ? 'selected' : ''}>Botu Durdur</option>
          </select>
        </label>`;
      case 'party_join':
        return `<label class="field">Hedef Grup (boş: üye olduğu grup)
          <select data-p="groupId">
            <option value="">Otomatik (Üye Olduğu Grup)</option>
            ${state.groups.map((g) => `<option value="${escapeHtml(g.id)}" ${p.groupId === g.id ? 'selected' : ''}>${escapeHtml(g.name)}</option>`).join('')}
          </select>
        </label>`;
      case 'branch':
        return `<label class="field">Koşul DOĞRU ise (Then)
          <select data-p="thenTemplateId">
            <option value="">— Hiçbiri —</option>
            ${otherTemplates}
          </select>
        </label>
        <label class="field">Koşul YANLIŞ ise (Else)
          <select data-p="elseTemplateId">
            <option value="">— Hiçbiri —</option>
            ${otherTemplates}
          </select>
        </label>
        <div style="grid-column:1/-1" data-branch-cond></div>`;
      default:
        return '';
    }
  }

  function renderSteps() {
    const host = $('stepsHost');
    const steps = state.draft?.steps || [];
    $('stepsHeading').textContent = `Adımlar (${steps.length})`;
    host.innerHTML = '';
    if (!steps.length) {
      host.innerHTML = '<div class="hint" style="padding:12px 0">Henüz adım eklenmedi. Yukarıdan bir adım türü seçip <strong>+ Adım Ekle</strong>\'ye tıklayın.</div>';
      return;
    }

    steps.forEach((step, idx) => {
      const card = document.createElement('div');
      card.className = 'step-card';
      card.innerHTML = `
        <div class="step-head">
          <div class="inline-form" style="gap:8px;flex:1">
            <span class="step-num">#${idx + 1}</span>
            <span class="badge badge-gold">${escapeHtml(STEP_LABELS[step.type] || step.type)}</span>
            <input data-step-label type="text" value="${escapeHtml(step.label || '')}" placeholder="Adım açıklaması (ops.)" style="flex:1;min-width:160px;padding:4px 8px;font-size:13px">
          </div>
          <div class="inline-form" style="gap:4px">
            <button type="button" class="btn btn-sm" data-up ${idx === 0 ? 'disabled' : ''}>↑</button>
            <button type="button" class="btn btn-sm" data-down ${idx === steps.length - 1 ? 'disabled' : ''}>↓</button>
            <button type="button" class="btn btn-sm btn-danger" data-del-step>×</button>
          </div>
        </div>
        <div class="step-params">${stepParamFields(step)}</div>
        <details class="step-adv" ${step.condition?.rules?.length || step.onFail !== 'stop' ? 'open' : ''}>
          <summary>Adım Koşulu &amp; Hata Yönetimi (${step.condition?.rules?.length || 0} koşul · Hata: ${escapeHtml(step.onFail || 'stop')})</summary>
          <div class="inline-form" style="gap:10px;flex-wrap:wrap;margin-top:8px">
            <label class="field" style="min-width:140px">Koşul Sağlanmazsa
              <select data-ocf>
                <option value="skip" ${step.onConditionFalse !== 'stop' ? 'selected' : ''}>Adımı Atla (Skip)</option>
                <option value="stop" ${step.onConditionFalse === 'stop' ? 'selected' : ''}>Şablonu Durdur</option>
              </select>
            </label>
            <label class="field" style="min-width:140px">Hata Olursa (onFail)
              <select data-onfail>
                <option value="stop" ${step.onFail === 'stop' ? 'selected' : ''}>Durdur (Stop)</option>
                <option value="skip" ${step.onFail === 'skip' ? 'selected' : ''}>Atla (Skip)</option>
                <option value="retry" ${step.onFail === 'retry' ? 'selected' : ''}>Tekrar Dene (Retry)</option>
              </select>
            </label>
            <label class="field" style="width:90px">Deneme
              <input data-retries type="number" min="0" max="5" value="${step.retries ?? 1}">
            </label>
            <label class="field" style="width:120px">Zaman Aşımı (ms)
              <input data-timeout type="number" min="1000" max="180000" step="1000" value="${step.timeoutMs ?? 25000}">
            </label>
          </div>
          <div data-step-cond></div>
        </details>`;

      // Param bindings
      card.querySelector('[data-step-label]').addEventListener('input', (e) => { step.label = e.target.value; });
      card.querySelector('[data-up]').addEventListener('click', () => {
        [steps[idx - 1], steps[idx]] = [steps[idx], steps[idx - 1]];
        renderSteps();
      });
      card.querySelector('[data-down]').addEventListener('click', () => {
        [steps[idx + 1], steps[idx]] = [steps[idx], steps[idx + 1]];
        renderSteps();
      });
      card.querySelector('[data-del-step]').addEventListener('click', () => {
        steps.splice(idx, 1);
        renderSteps();
      });

      card.querySelectorAll('[data-p]').forEach((el) => {
        const key = el.dataset.p;
        if (el.tagName === 'SELECT' && step.params[key] !== undefined) el.value = String(step.params[key]);
        el.addEventListener(el.tagName === 'SELECT' ? 'change' : 'input', () => {
          step.params[key] = el.type === 'number' ? (el.value === '' ? '' : Number(el.value)) : el.value;
        });
      });
      card.querySelectorAll('[data-pbool]').forEach((el) => {
        el.addEventListener('change', () => { step.params[el.dataset.pbool] = el.checked; });
      });
      card.querySelectorAll('[data-pboolsel]').forEach((el) => {
        el.addEventListener('change', () => { step.params[el.dataset.pboolsel] = el.value === 'true'; });
      });

      card.querySelector('[data-ocf]').addEventListener('change', (e) => { step.onConditionFalse = e.target.value; });
      card.querySelector('[data-onfail]').addEventListener('change', (e) => { step.onFail = e.target.value; });
      card.querySelector('[data-retries]').addEventListener('input', (e) => { step.retries = Number(e.target.value) || 0; });
      card.querySelector('[data-timeout]').addEventListener('input', (e) => { step.timeoutMs = Number(e.target.value) || 25000; });

      // Branch condition editor
      const branchCondHost = card.querySelector('[data-branch-cond]');
      if (branchCondHost) {
        step.params.condition = ensureCond(step.params.condition);
        const rerenderBranch = (full) => { if (full) renderConditionEditor(branchCondHost, step.params.condition, rerenderBranch, 0); };
        renderConditionEditor(branchCondHost, step.params.condition, rerenderBranch, 0);
      }

      // Step condition editor
      const stepCondHost = card.querySelector('[data-step-cond]');
      step.condition = ensureCond(step.condition);
      const rerenderStepCond = (full) => { if (full) renderConditionEditor(stepCondHost, step.condition, rerenderStepCond, 0); };
      renderConditionEditor(stepCondHost, step.condition, rerenderStepCond, 0);

      host.appendChild(card);
    });
  }

  // ------------------------------------------------------------------ Render genel

  function renderSidebar() {
    const ul = $('tplList');
    $('tplListEmpty').hidden = state.templates.length > 0;
    ul.innerHTML = state.templates.map((t) => {
      const active = t.id === state.selectedId ? 'active' : '';
      const prof = t.profile === 'ko_1298' ? '<span class="badge badge-info">1298</span>'
        : (t.profile === 'usko_modern' ? '<span class="badge">USKO</span>' : '<span class="badge">Tümü</span>');
      return `<li class="${active}" data-tid="${escapeHtml(t.id)}">
        <div class="t-top">
          <span class="t-name">${escapeHtml(t.name)}</span>
          ${prof}
        </div>
        <div class="t-meta">
          <span>${(t.steps || []).length} adım</span>
          <span>Öncelik: ${t.priority ?? 50}</span>
          <span>${(t.preconditions?.rules || []).length} kural</span>
        </div>
      </li>`;
    }).join('');
  }

  function renderTargetSelect() {
    const sel = $('runTargetSelect');
    const prev = sel.value;
    const grpOpts = state.groups.map((g) => `<option value="group:${escapeHtml(g.id)}">Grup: ${escapeHtml(g.name)} (${g.stats?.inGame || 0}/${g.stats?.total || 0} oyunda)</option>`).join('');
    const charOpts = state.players.map((p) => `<option value="char:${escapeHtml(p.manager)}\n${escapeHtml(p.player)}">Karakter: ${escapeHtml(p.characterName)} (${escapeHtml(p.manager)} · ${escapeHtml(p.stage)})</option>`).join('');
    sel.innerHTML = `
      ${grpOpts ? `<optgroup label="Parti / Filo Grupları">${grpOpts}</optgroup>` : ''}
      ${charOpts ? `<optgroup label="Tekil Karakterler">${charOpts}</optgroup>` : '<option value="">Hedef yok</option>'}`;
    if (prev && [...sel.options].some((o) => o.value === prev)) sel.value = prev;
  }

  function renderRuns() {
    const tbody = $('runsRows');
    if (!state.runs.length) {
      tbody.innerHTML = '<tr><td colspan="7" class="muted" style="text-align:center;padding:18px">Henüz şablon çalıştırma kaydı yok.</td></tr>';
      return;
    }
    const badgeOf = (st) => {
      if (st === 'running') return 'badge-info';
      if (st === 'done') return 'badge-ok';
      if (st === 'queued' || st === 'awaiting_recovery') return 'badge-warn';
      if (st === 'failed') return 'badge-err';
      return '';
    };
    tbody.innerHTML = state.runs.map((r) => {
      const canCancel = r.status === 'running' || r.status === 'queued' || r.status === 'awaiting_recovery';
      const doneCnt = (r.completedSteps || []).length;
      return `<tr>
        <td><strong>${escapeHtml(r.characterName || r.player)}</strong><div class="muted small">${escapeHtml(r.manager)}</div></td>
        <td>${escapeHtml(r.templateName || r.templateId)}</td>
        <td>${r.priority ?? 50}</td>
        <td><span class="badge ${badgeOf(r.status)}">${escapeHtml(r.status)}</span></td>
        <td>Adım ${Number(r.stepIndex || 0) + (r.status === 'done' ? 0 : 1)} (${doneCnt} tamamlandı)</td>
        <td class="small ${r.status === 'failed' ? 'text-err' : 'muted'}">${escapeHtml(r.error || '—')}</td>
        <td>${canCancel ? `<button type="button" class="btn btn-sm btn-danger" data-cancel-run="${escapeHtml(r.id)}">İptal</button>` : '—'}</td>
      </tr>`;
    }).join('');
  }

  function renderTriggers() {
    $('trigCount').textContent = String(state.triggers.filter((t) => t.enabled).length);
    const tbody = $('triggersRows');
    if (!tbody) return;
    if (!state.triggers.length) {
      tbody.innerHTML = '<tr><td colspan="8" class="muted" style="text-align:center;padding:22px">Henüz otomatik tetikleyici yok. "+ Yeni Tetikleyici" ile drop, pazar, seviye veya envanter kuralları oluşturun.</td></tr>';
      return;
    }
    const describeEv = (t) => {
      const meta = state.eventTypes[t.eventType]?.label || t.eventType;
      const c = t.eventConfig || {};
      let detail = '';
      if (t.eventType === 'item_gained') detail = c.itemId ? `ItemID ${c.itemId} (+${c.minDelta || 1})` : `Herhangi eşya (+${c.minDelta || 1})`;
      else if (t.eventType === 'market_match') detail = `Vitrin ItemID ${c.itemId || '-'}`;
      else if (t.eventType === 'level_reached') detail = `Lv >= ${c.minLevel || 1}`;
      else if (t.eventType === 'inv_low') detail = `Boş yuva <= ${c.maxInvFree ?? 3}`;
      else if (t.eventType === 'zone_entered') detail = c.zone != null ? `Zone ${c.zone}` : 'Herhangi bölge';
      else if (t.eventType === 'periodic') detail = `Her ${c.intervalSec || 300} sn`;
      return `<strong>${escapeHtml(meta)}</strong><div class="muted small">${escapeHtml(detail)}</div>`;
    };
    const describeScope = (t) => {
      if (t.scopeType === 'group') return `Grup: ${escapeHtml(t.groupName || t.groupId)}`;
      if (t.scopeType === 'characters') return `${(t.targets || []).length} karakter`;
      return 'Tüm karakterler';
    };
    tbody.innerHTML = state.triggers.map((t) => `<tr>
      <td><button type="button" class="btn btn-sm ${t.enabled ? 'btn-primary' : ''}" data-trig-toggle="${escapeHtml(t.id)}">${t.enabled ? 'Açık' : 'Kapalı'}</button></td>
      <td><strong>${escapeHtml(t.name)}</strong><div class="muted small">${(t.condition?.rules || []).length} ek koşul</div></td>
      <td>${describeEv(t)}</td>
      <td>${describeScope(t)}</td>
      <td>${escapeHtml(t.templateName || t.templateId)}</td>
      <td>Öncelik ${t.priority} · ${t.cooldownSec}s</td>
      <td class="muted small">${t.lastFiredAt ? formatDate(t.lastFiredAt) : '—'}</td>
      <td>
        <div class="inline-form" style="gap:4px">
          <button type="button" class="btn btn-sm" data-trig-test="${escapeHtml(t.id)}" title="Kapsamdaki oyunda olan karakterlerde hemen dene">Test</button>
          <button type="button" class="btn btn-sm" data-trig-edit="${escapeHtml(t.id)}">Düzenle</button>
          <button type="button" class="btn btn-sm btn-danger" data-trig-del="${escapeHtml(t.id)}">Sil</button>
        </div>
      </td>
    </tr>`).join('');
  }

  async function openTriggerModal(existing = null) {
    if (!state.templates.length) return toast('Önce en az bir şablon oluşturun', 'error');
    const condDraft = ensureCond(existing?.condition ? structuredClone(existing.condition) : { logic: 'AND', rules: [] });
    const evType = existing?.eventType || 'item_gained';
    const evCfg = existing?.eventConfig || {};
    const scopeType = existing?.scopeType || 'all';
    const pickedChars = new Set((existing?.targets || []).map((x) => `${x.manager}\n${x.player}`));

    const eventTypeOpts = Object.entries(state.eventTypes).map(([k, m]) =>
      `<option value="${escapeHtml(k)}" ${k === evType ? 'selected' : ''}>${escapeHtml(m.label)}</option>`).join('');
    const tplOpts = state.templates.map((t) =>
      `<option value="${escapeHtml(t.id)}" ${t.id === existing?.templateId ? 'selected' : ''}>${escapeHtml(t.name)}</option>`).join('');
    const grpOpts = state.groups.map((g) =>
      `<option value="${escapeHtml(g.id)}" ${g.id === existing?.groupId ? 'selected' : ''}>${escapeHtml(g.name)}</option>`).join('');

    const eventFieldsHtml = (type, cfg) => {
      if (type === 'item_gained') {
        return `<label class="field">Eşya ID (0/boş: herhangi yeni eşya)<input name="evItemId" type="number" value="${escapeHtml(cfg.itemId ?? '')}" placeholder="Örn: 379021000"></label>
          <label class="field">Min. Artış Adedi<input name="evMinDelta" type="number" min="1" value="${cfg.minDelta ?? 1}"></label>`;
      }
      if (type === 'market_match') {
        return `<label class="field">Vitrinde Aranacak Eşya ID<input name="evItemId" type="number" required value="${escapeHtml(cfg.itemId ?? '')}" placeholder="Örn: 379021000"></label>`;
      }
      if (type === 'level_reached') {
        return `<label class="field">En Az Seviye (Lv >=)<input name="evMinLevel" type="number" min="1" max="100" value="${cfg.minLevel ?? 10}"></label>`;
      }
      if (type === 'inv_low') {
        return `<label class="field">Envanter Boş Yuva Eşiği (<=)<input name="evMaxInvFree" type="number" min="0" max="28" value="${cfg.maxInvFree ?? 3}"></label>`;
      }
      if (type === 'zone_entered') {
        return `<label class="field">Bölge ID (boş: herhangi değişim)<input name="evZone" type="number" value="${escapeHtml(cfg.zone ?? '')}" placeholder="Örn: 21"></label>`;
      }
      if (type === 'periodic') {
        return `<label class="field">Aralık (saniye, min 15)<input name="evIntervalSec" type="number" min="15" max="86400" value="${cfg.intervalSec ?? 300}"></label>`;
      }
      return '';
    };

    const body = `
      <div class="grid-2" style="gap:10px;margin-bottom:10px">
        <label class="field">Tetikleyici Adı
          <input name="name" required maxlength="80" value="${escapeHtml(existing?.name || '')}" placeholder="Örn: Bus Düşünce Bankaya/Prieste Git">
        </label>
        <label class="field">Çalıştırılacak Şablon
          <select name="templateId" required>${tplOpts}</select>
        </label>
      </div>
      <div class="grid-2" style="gap:10px;margin-bottom:10px">
        <label class="field">Olay Türü
          <select name="eventType" id="trigEvType">${eventTypeOpts}</select>
        </label>
        <div class="inline-form" style="gap:10px">
          <label class="field" style="flex:1">Öncelik (1-100)
            <input name="priority" type="number" min="1" max="100" value="${existing?.priority ?? 65}">
          </label>
          <label class="field" style="flex:1">Cooldown (sn)
            <input name="cooldownSec" type="number" min="5" max="86400" value="${existing?.cooldownSec ?? 60}">
          </label>
        </div>
      </div>
      <div id="trigEvCfg" class="grid-2" style="gap:10px;margin-bottom:10px">${eventFieldsHtml(evType, evCfg)}</div>
      <div class="grid-2" style="gap:10px;margin-bottom:10px">
        <label class="field">Kapsam
          <select name="scopeType" id="trigScopeType">
            <option value="all" ${scopeType === 'all' ? 'selected' : ''}>Oyundaki Tüm Karakterler</option>
            <option value="group" ${scopeType === 'group' ? 'selected' : ''}>Belirli Parti / Filo Grubu</option>
            <option value="characters" ${scopeType === 'characters' ? 'selected' : ''}>Seçili Karakterler</option>
          </select>
        </label>
        <label class="field" id="trigGroupWrap" ${scopeType === 'group' ? '' : 'hidden'}>Hedef Grup
          <select name="groupId">${grpOpts || '<option value="">Grup yok</option>'}</select>
        </label>
      </div>
      <div id="trigCharsWrap" style="margin-bottom:10px;max-height:140px;overflow-y:auto;border:1px solid var(--border);border-radius:4px;padding:6px" ${scopeType === 'characters' ? '' : 'hidden'}>
        ${state.players.map((p) => `<label class="check" style="display:block;padding:2px 0">
          <input type="checkbox" data-trig-char="${escapeHtml(p.key)}" data-mgr="${escapeHtml(p.manager)}" data-plr="${escapeHtml(p.player)}" data-cname="${escapeHtml(p.characterName)}" ${pickedChars.has(p.key) ? 'checked' : ''}>
          ${escapeHtml(p.characterName)} <span class="muted small">(${escapeHtml(p.manager)})</span>
        </label>`).join('') || '<span class="muted small">Karakter yok</span>'}
      </div>
      <fieldset>
        <legend>Ek Koşullar (VE / VEYA — opsiyonel)</legend>
        <div id="trigCondHost"></div>
      </fieldset>
      <label class="check" style="margin-top:8px"><input type="checkbox" name="enabled" ${existing?.enabled !== false ? 'checked' : ''}> Tetikleyici aktif</label>`;

    const saved = await modal({
      title: existing ? `Tetikleyici Düzenle: ${existing.name}` : 'Yeni Otomatik Tetikleyici',
      wide: true,
      submitText: existing ? 'Kaydet' : 'Oluştur',
      body,
      onOpen(form) {
        const condHost = form.querySelector('#trigCondHost');
        const rerender = (full) => { if (full) renderConditionEditor(condHost, condDraft, rerender, 0); };
        renderConditionEditor(condHost, condDraft, rerender, 0);

        form.querySelector('#trigEvType').addEventListener('change', (e) => {
          form.querySelector('#trigEvCfg').innerHTML = eventFieldsHtml(e.target.value, {});
        });
        form.querySelector('#trigScopeType').addEventListener('change', (e) => {
          form.querySelector('#trigGroupWrap').hidden = e.target.value !== 'group';
          form.querySelector('#trigCharsWrap').hidden = e.target.value !== 'characters';
        });
      },
      async onSubmit(form) {
        const type = form.eventType.value;
        const cfg = {};
        if (form.evItemId) cfg.itemId = Number(form.evItemId.value) || 0;
        if (form.evMinDelta) cfg.minDelta = Number(form.evMinDelta.value) || 1;
        if (form.evMinLevel) cfg.minLevel = Number(form.evMinLevel.value) || 1;
        if (form.evMaxInvFree) cfg.maxInvFree = Number(form.evMaxInvFree.value) || 0;
        if (form.evZone && form.evZone.value !== '') cfg.zone = Number(form.evZone.value);
        if (form.evIntervalSec) cfg.intervalSec = Number(form.evIntervalSec.value) || 300;
        const targets = [...form.querySelectorAll('input[data-trig-char]:checked')].map((el) => ({
          manager: el.dataset.mgr, player: el.dataset.plr, characterName: el.dataset.cname,
        }));
        const payload = {
          name: form.name.value.trim(),
          enabled: form.enabled.checked,
          scopeType: form.scopeType.value,
          groupId: form.scopeType.value === 'group' ? (form.groupId?.value || '') : '',
          targets: form.scopeType.value === 'characters' ? targets : [],
          eventType: type,
          eventConfig: cfg,
          condition: condDraft,
          templateId: form.templateId.value,
          priority: Number(form.priority.value) || 60,
          cooldownSec: Number(form.cooldownSec.value) || 60,
        };
        if (existing) return api('PUT', `/api/triggers/${encodeURIComponent(existing.id)}`, payload);
        return api('POST', '/api/triggers', payload);
      },
    });
    if (saved) {
      toast(existing ? 'Tetikleyici güncellendi' : 'Tetikleyici oluşturuldu', 'ok');
      await loadAll(true);
    }
  }

  function render() {
    renderSidebar();
    renderTargetSelect();
    renderRuns();
    renderTriggers();
    const isTrigTab = state.activeTab === 'triggers';
    $('tabBtnEditor')?.classList.toggle('active', !isTrigTab);
    $('tabBtnTriggers')?.classList.toggle('active', isTrigTab);
    $('triggersView').hidden = !isTrigTab;
    $('tplMainWrap').hidden = isTrigTab;
    const d = state.draft;
    $('emptyState').hidden = !!d;
    $('editorView').hidden = !d;
    if (!d) return;

    $('edHeading').textContent = d.name || 'Yeni Şablon';
    $('edName').value = d.name || '';
    $('edDesc').value = d.description || '';
    $('edProfile').value = d.profile || 'any';
    $('edBotPolicy').value = d.botPolicy || 'pause_resume';
    $('edPriority').value = d.priority ?? 50;

    d.preconditions = ensureCond(d.preconditions);
    const rerenderPre = (full) => { if (full) renderConditionEditor($('precondHost'), d.preconditions, rerenderPre, 0); };
    renderConditionEditor($('precondHost'), d.preconditions, rerenderPre, 0);
    renderSteps();
  }

  // ------------------------------------------------------------------ Hedef çözümleme & Dry-Run / Run

  function selectedTargetPayload() {
    const v = $('runTargetSelect').value;
    if (!v) return null;
    if (v.startsWith('group:')) return { groupId: v.slice(6) };
    if (v.startsWith('char:')) {
      const [manager, player] = v.slice(5).split('\n');
      return { targets: [{ manager, player }] };
    }
    return null;
  }

  async function saveCurrent(silent = false) {
    if (!state.draft) return null;
    state.draft.name = $('edName').value.trim();
    state.draft.description = $('edDesc').value.trim();
    state.draft.profile = $('edProfile').value;
    state.draft.botPolicy = $('edBotPolicy').value;
    state.draft.priority = Number($('edPriority').value) || 50;
    const saved = await api('PUT', `/api/templates/${encodeURIComponent(state.draft.id)}`, state.draft);
    const idx = state.templates.findIndex((t) => t.id === saved.id);
    if (idx >= 0) state.templates[idx] = saved;
    state.draft = structuredClone(saved);
    if (!silent) toast('Şablon kaydedildi', 'ok');
    renderSidebar();
    $('edHeading').textContent = saved.name;
    return saved;
  }

  // ------------------------------------------------------------------ Olaylar

  async function createNewTemplate(preset = null) {
    const base = preset ? structuredClone(preset) : {
      name: `Yeni Şablon ${state.templates.length + 1}`,
      description: '',
      profile: 'any',
      botPolicy: 'pause_resume',
      priority: 50,
      preconditions: { logic: 'AND', rules: [] },
      steps: [],
    };
    let name = base.name;
    let n = 2;
    while (state.templates.some((t) => t.name.toLowerCase() === name.toLowerCase())) name = `${base.name} (${n++})`;
    base.name = name;
    try {
      const created = await api('POST', '/api/templates', base);
      state.selectedId = created.id;
      localStorage.setItem(STORAGE_KEY, created.id);
      toast(`"${created.name}" oluşturuldu`, 'ok');
      await loadAll(false);
    } catch (err) {
      toast(err.message, 'error');
    }
  }

  $('btnNewTpl').addEventListener('click', () => createNewTemplate(null));
  $('btnEmptyNew').addEventListener('click', () => createNewTemplate(null));
  $('presetSelect').addEventListener('change', (e) => {
    const k = e.target.value;
    e.target.value = '';
    if (k && PRESETS[k]) createNewTemplate(PRESETS[k]);
  });

  $('tplList').addEventListener('click', (e) => {
    const li = e.target.closest('li[data-tid]');
    if (li) selectTemplate(li.dataset.tid);
  });

  $('btnSaveTpl').addEventListener('click', () => saveCurrent(false).catch((e) => toast(e.message, 'error')));

  $('btnDupTpl').addEventListener('click', async () => {
    if (!state.draft) return;
    try {
      const copy = await api('POST', `/api/templates/${encodeURIComponent(state.draft.id)}/duplicate`);
      state.selectedId = copy.id;
      toast(`Kopyalandı: ${copy.name}`, 'ok');
      await loadAll(false);
    } catch (err) { toast(err.message, 'error'); }
  });

  $('btnDelTpl').addEventListener('click', async () => {
    if (!state.draft) return;
    const ok = await confirm(`"${state.draft.name}" şablonu silinsin mi?`, { title: 'Şablonu Sil', danger: true, confirmText: 'Sil' });
    if (!ok) return;
    try {
      await api('DELETE', `/api/templates/${encodeURIComponent(state.draft.id)}`);
      state.selectedId = '';
      toast('Şablon silindi', 'ok');
      await loadAll(false);
    } catch (err) { toast(err.message, 'error'); }
  });

  $('btnAddStep').addEventListener('click', () => {
    if (!state.draft) return;
    const type = $('newStepType').value;
    state.draft.steps.push({
      type,
      label: STEP_LABELS[type] || type,
      params: {},
      onConditionFalse: 'skip',
      onFail: 'stop',
      retries: 1,
      timeoutMs: 25000,
    });
    renderSteps();
  });

  $('btnDryRun').addEventListener('click', async () => {
    const target = selectedTargetPayload();
    if (!target) return toast('Önce hedef grup veya karakter seçin', 'error');
    try {
      await saveCurrent(true);
      const res = await api('POST', `/api/templates/${encodeURIComponent(state.draft.id)}/dry-run`, target);
      const box = $('dryRunBox');
      box.hidden = false;
      box.innerHTML = `
        <div class="inline-form" style="justify-content:space-between;margin-bottom:8px">
          <strong>Dry-Run Sonucu: ${res.eligibleCount}/${res.total} karakter uygun</strong>
          <button type="button" class="btn btn-sm" id="btnCloseDry">Kapat</button>
        </div>
        ${(res.results || []).map((r) => `
          <div class="dry-row ${r.eligible ? 'ok' : 'fail'}">
            <div>
              <strong>${escapeHtml(r.characterName)}</strong>
              <span class="muted small">(${escapeHtml(r.manager)} · ${r.level ? `Lv ${r.level}` : r.stage}${r.zoneName ? ` · ${escapeHtml(r.zoneName)}` : ''})</span>
              ${!r.eligible && r.reasons?.length ? `<div class="small text-err">${escapeHtml(r.reasons.join(' · '))}</div>` : ''}
            </div>
            <span class="badge ${r.eligible ? 'badge-ok' : 'badge-err'}">${r.eligible ? 'Uygun' : 'Uygun Değil'}</span>
          </div>`).join('')}`;
      $('btnCloseDry')?.addEventListener('click', () => { box.hidden = true; });
    } catch (err) {
      toast(err.message, 'error');
    }
  });

  $('btnRunNow').addEventListener('click', async () => {
    const target = selectedTargetPayload();
    if (!target) return toast('Önce hedef grup veya karakter seçin', 'error');
    try {
      await saveCurrent(true);
      const staggerMs = Number($('runStagger').value) || 0;
      const res = await api('POST', `/api/templates/${encodeURIComponent(state.draft.id)}/run`, { ...target, staggerMs });
      toast(`${res.queued} karakter için kuyruğa alındı`, 'ok');
      await loadAll(true);
    } catch (err) {
      toast(err.message, 'error');
    }
  });

  $('btnRefreshRuns').addEventListener('click', () => loadAll(true));

  $('tabBtnEditor')?.addEventListener('click', () => { state.activeTab = 'editor'; render(); });
  $('tabBtnTriggers')?.addEventListener('click', () => { state.activeTab = 'triggers'; render(); });
  $('btnRefreshTrigs')?.addEventListener('click', () => loadAll(true));
  $('btnNewTrigger')?.addEventListener('click', () => openTriggerModal(null));

  $('triggersRows')?.addEventListener('click', async (e) => {
    const tgl = e.target.closest('[data-trig-toggle]');
    if (tgl) {
      const trig = state.triggers.find((x) => x.id === tgl.dataset.trigToggle);
      if (!trig) return;
      try {
        await api('PUT', `/api/triggers/${encodeURIComponent(trig.id)}`, { enabled: !trig.enabled });
        await loadAll(true);
      } catch (err) { toast(err.message, 'error'); }
      return;
    }
    const test = e.target.closest('[data-trig-test]');
    if (test) {
      try {
        const res = await api('POST', `/api/triggers/${encodeURIComponent(test.dataset.trigTest)}/test`);
        toast(`Test: ${res.firedCount}/${res.matched} karakterde tetiklendi`, res.firedCount ? 'ok' : 'warn');
        await loadAll(true);
      } catch (err) { toast(err.message, 'error'); }
      return;
    }
    const edit = e.target.closest('[data-trig-edit]');
    if (edit) {
      const trig = state.triggers.find((x) => x.id === edit.dataset.trigEdit);
      if (trig) openTriggerModal(trig);
      return;
    }
    const del = e.target.closest('[data-trig-del]');
    if (del) {
      const trig = state.triggers.find((x) => x.id === del.dataset.trigDel);
      if (!trig) return;
      const ok = await confirm(`"${trig.name}" tetikleyicisi silinsin mi?`, { title: 'Tetikleyiciyi Sil', danger: true, confirmText: 'Sil' });
      if (!ok) return;
      try {
        await api('DELETE', `/api/triggers/${encodeURIComponent(trig.id)}`);
        toast('Tetikleyici silindi', 'ok');
        await loadAll(true);
      } catch (err) { toast(err.message, 'error'); }
    }
  });

  $('runsRows').addEventListener('click', async (e) => {
    const btn = e.target.closest('[data-cancel-run]');
    if (!btn) return;
    try {
      await api('POST', `/api/task-runs/${encodeURIComponent(btn.dataset.cancelRun)}/cancel`);
      toast('İptal isteği gönderildi', 'ok');
      await loadAll(true);
    } catch (err) { toast(err.message, 'error'); }
  });

  await loadAll(false);
})();
