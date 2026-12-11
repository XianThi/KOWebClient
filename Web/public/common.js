'use strict';

// Tüm sayfalarda ortak yardımcılar: API çağrısı, üst menü, bildirim, div tabanlı modal pencereler, biçimlendirme.
window.KO = (() => {
  const $ = (id) => document.getElementById(id);

  function escapeHtml(value) {
    return String(value ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }

  async function api(method, url, body) {
    const options = { method, credentials: 'same-origin', headers: {} };
    if (body !== undefined) {
      options.headers['Content-Type'] = 'application/json';
      options.body = JSON.stringify(body);
    }
    const res = await fetch(url, options);
    const data = await res.json().catch(() => ({}));
    if (!res.ok) throw new Error(data.error || `İstek başarısız (${res.status})`);
    return data;
  }

  let toastTimer = null;
  function toast(message, isError = false) {
    let el = $('toast');
    if (!el) {
      el = document.createElement('div');
      el.id = 'toast';
      document.body.appendChild(el);
    }
    el.textContent = message;
    el.className = isError ? 'toast err' : 'toast';
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, isError ? 5000 : 2500);
  }

  // ------------------------------------------------------------ Biçimlendirme

  function formatDate(ms, withTime = true) {
    if (!ms) return '-';
    const d = new Date(ms);
    return withTime ? d.toLocaleString('tr-TR', { hour12: false }) : d.toLocaleDateString('tr-TR');
  }

  function formatBytes(n) {
    n = Number(n) || 0;
    if (n < 1024) return `${n} B`;
    if (n < 1024 * 1024) return `${(n / 1024).toFixed(1).replace('.', ',')} KB`;
    if (n < 1024 ** 3) return `${(n / 1024 / 1024).toFixed(1).replace('.', ',')} MB`;
    return `${(n / 1024 ** 3).toFixed(2).replace('.', ',')} GB`;
  }

  function formatNumber(n) {
    return Number(n || 0).toLocaleString('tr-TR');
  }

  // 93784000 -> "1g 02:03:04"
  function formatDuration(ms) {
    let s = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
    const days = Math.floor(s / 86400);
    s %= 86400;
    const pad = (v) => String(v).padStart(2, '0');
    const hms = `${pad(Math.floor(s / 3600))}:${pad(Math.floor((s % 3600) / 60))}:${pad(s % 60)}`;
    return days > 0 ? `${days}g ${hms}` : hms;
  }

  // <input type="date"> değeri <-> gün sonu zaman damgası
  function dateInputToMs(value) {
    if (!value) return null;
    const [y, m, d] = value.split('-').map(Number);
    return new Date(y, m - 1, d, 23, 59, 59).getTime();
  }

  function msToDateInput(ms) {
    if (!ms) return '';
    const d = new Date(ms);
    const pad = (n) => String(n).padStart(2, '0');
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;
  }

  // ------------------------------------------------------------ Modal (div tabanlı)
  //
  // KO.modal({ title, body | template, submitText, cancelText, danger, wide, onOpen(form), onSubmit(form, data) })
  //   -> Promise<onSubmit dönüşü | true | null (iptal)>
  // onSubmit hata fırlatırsa mesaj pencere içinde gösterilir ve pencere açık kalır.

  function modal({ title, body = '', template, submitText = 'Kaydet', cancelText = 'Vazgeç', danger = false, wide = false, hideSubmit = false, onOpen, onSubmit } = {}) {
    return new Promise((resolve) => {
      const backdrop = document.createElement('div');
      backdrop.className = 'modal-backdrop';
      backdrop.innerHTML = `
        <form class="modal${wide ? ' wide' : ''}" novalidate role="dialog" aria-modal="true">
          <div class="modal-head">
            <h3>${escapeHtml(title || '')}</h3>
            <button type="button" class="modal-close" aria-label="Kapat">×</button>
          </div>
          <div class="modal-body"></div>
          <div class="modal-foot">
            <div class="modal-error" style="flex:1;align-self:center"></div>
            ${cancelText ? `<button type="button" class="btn btn-ghost" data-cancel>${escapeHtml(cancelText)}</button>` : ''}
            ${hideSubmit ? '' : `<button type="submit" class="btn ${danger ? 'btn-danger' : 'btn-primary'}">${escapeHtml(submitText)}</button>`}
          </div>
        </form>`;

      const form = backdrop.querySelector('form');
      const content = form.querySelector('.modal-body');
      if (template) content.appendChild(document.getElementById(template).content.cloneNode(true));
      else if (body instanceof Node) content.appendChild(body);
      else content.innerHTML = body;

      const error = form.querySelector('.modal-error');
      const previousFocus = document.activeElement;

      const close = (value) => {
        document.removeEventListener('keydown', onKey);
        backdrop.remove();
        if (previousFocus && previousFocus.focus) previousFocus.focus();
        resolve(value);
      };
      const onKey = (e) => {
        if (e.key === 'Escape') close(null);
      };

      form.querySelector('.modal-close').addEventListener('click', () => close(null));
      form.querySelector('[data-cancel]')?.addEventListener('click', () => close(null));
      backdrop.addEventListener('mousedown', (e) => { if (e.target === backdrop) close(null); });
      document.addEventListener('keydown', onKey);

      form.addEventListener('submit', async (e) => {
        e.preventDefault();
        error.textContent = '';
        // Tarayıcının kendi doğrulama balonları yerine ilk hatalı alan mesajı gösterilir.
        // (fieldset de :invalid olur; yalnızca form alanlarına bakılır)
        const invalid = form.querySelector('input:invalid, select:invalid, textarea:invalid');
        if (invalid) {
          const label = invalid.closest('label')?.firstChild?.textContent?.trim();
          const group = invalid.closest('fieldset')?.querySelector('legend')?.textContent?.trim();
          const name = [group, label].filter(Boolean).join(' · ');
          error.textContent = name ? `${name}: ${invalid.validationMessage}` : invalid.validationMessage;
          invalid.focus();
          return;
        }
        const button = form.querySelector('button[type="submit"]');
        if (button) button.disabled = true;
        try {
          const result = onSubmit ? await onSubmit(form, new FormData(form)) : true;
          close(result === undefined ? true : result);
        } catch (err) {
          error.textContent = err.message;
          if (button) button.disabled = false;
        }
      });

      document.body.appendChild(backdrop);
      if (onOpen) onOpen(form);
      const first = form.querySelector('.modal-body input:not([type="hidden"]):not([disabled]), .modal-body select, .modal-body textarea');
      (first || form.querySelector('button[type="submit"]') || form).focus();
      if (first && first.select && first.type !== 'checkbox') first.select();
    });
  }

  // Oyun mesaj kutusu (eski istemci MessageBox: Evet/Hayır, Tamam/İptal): buttons [{label, value, primary?}].
  // Aynı id ile açık bir kutu varsa yenisi açılmaz; close(id) dışarıdan kapatır (ör. karakter dirilince).
  const messageBoxes = new Map();
  function messageBox({ id = '', title = 'Bilgi', text = '', buttons = [{ label: 'Tamam', value: true, primary: true }] } = {}) {
    if (id && messageBoxes.has(id)) return messageBoxes.get(id).promise;
    let close;
    const promise = new Promise((resolve) => {
      const backdrop = document.createElement('div');
      backdrop.className = 'ko-msgbox-backdrop';
      backdrop.innerHTML = `<div class="ko-msgbox" role="alertdialog" aria-label="${escapeHtml(title)}">
          <div class="ko-msgbox-title">${escapeHtml(title)}</div>
          <div class="ko-msgbox-text">${escapeHtml(text)}</div>
          <div class="ko-msgbox-buttons">${buttons.map((b, i) => `<button type="button" class="ko-msgbox-btn${b.primary ? ' primary' : ''}" data-i="${i}">${escapeHtml(b.label)}</button>`).join('')}</div>
        </div>`;
      close = (value) => {
        if (!backdrop.isConnected) return;
        backdrop.remove();
        if (id) messageBoxes.delete(id);
        resolve(value);
      };
      backdrop.addEventListener('click', (e) => {
        const b = e.target.closest('[data-i]');
        if (b) close(buttons[Number(b.dataset.i)].value);
      });
      document.body.appendChild(backdrop);
      (backdrop.querySelector('.primary') || backdrop.querySelector('button'))?.focus();
    });
    if (id) messageBoxes.set(id, { promise, close: (v = null) => close(v) });
    return promise;
  }
  messageBox.close = (id, value = null) => messageBoxes.get(id)?.close(value);
  messageBox.isOpen = (id) => messageBoxes.has(id);

  function confirmBox(message, { title = 'Onay', confirmText = 'Evet', cancelText = 'Vazgeç', danger = false } = {}) {
    return modal({
      title,
      body: `<p class="modal-message">${escapeHtml(message)}</p>`,
      submitText: confirmText,
      cancelText,
      danger,
    }).then((r) => r === true);
  }

  // Tek alanlı giriş penceresi. İptal edilirse null döner.
  function promptBox({ title, label, value = '', placeholder = '', hint = '', submitText = 'Tamam', type = 'text', required = true } = {}) {
    return modal({
      title,
      body: `
        <label class="field">${escapeHtml(label || '')}
          <input name="value" type="${escapeHtml(type)}" value="${escapeHtml(value)}" placeholder="${escapeHtml(placeholder)}" ${required ? 'required' : ''}>
        </label>
        ${hint ? `<div class="hint">${escapeHtml(hint)}</div>` : ''}`,
      submitText,
      onSubmit: (form) => form.value.value.trim(),
    });
  }

  function alertBox(title, html, { okText = 'Tamam' } = {}) {
    return modal({ title, body: html, submitText: okText, cancelText: '' });
  }

  // ------------------------------------------------------------ Üst menü

  // Üst menüyü çizer ve yerel kimlik bilgisini döner (hesapsız panel: giriş / çıkış / profil yok).
  async function init(active) {
    const me = await api('GET', '/api/me');
    const links = [
      { href: '/', key: 'panel', text: 'Panel' },
      { href: '/live.html', key: 'live', text: 'Karakter tablosu' },
      { href: '/groups.html', key: 'groups', text: 'Partiler / Gruplar' },
      { href: '/templates.html', key: 'templates', text: 'Şablonlar' },
      { href: '/managers.html', key: 'managers', text: 'Manager süreçleri' },
      { href: '/characters.html', key: 'characters', text: 'Eşleştirme' },
      { href: '/servers.html', key: 'servers', text: 'Sunucular' },
      { href: '/game-accounts.html', key: 'gameAccounts', text: 'Hesaplar' },
      { href: '/proxies.html', key: 'proxies', text: 'Proxyler' },
      { href: '/test.html', key: 'test', text: 'Test' },
    ];

    $('topbar').innerHTML = `
      <div class="brand">KO Manager</div>
      <nav class="nav">${links.map((l) => `<a href="${l.href}" class="${l.key === active ? 'active' : ''}">${l.text}</a>`).join('')}</nav>
      <div class="top-right">
        <span id="navExtra"></span>
      </div>`;
    mountRecoveryBanner();
    return me;
  }

  // ---- 60 sn Yeniden Başlatma Kurtarma Çubuğu (tüm sayfalarda görünür)
  function mountRecoveryBanner() {
    if (document.getElementById('koRecoveryBar')) return;
    const bar = document.createElement('div');
    bar.id = 'koRecoveryBar';
    bar.hidden = true;
    bar.style.cssText = 'background:linear-gradient(180deg,rgba(120,84,22,.32),rgba(70,48,14,.28));border-bottom:1px solid var(--gold);padding:10px 18px;font-size:13px;';
    $('topbar').insertAdjacentElement('afterend', bar);

    let snapshot = { count: 0, runs: [] };

    function renderBar() {
      if (!snapshot.runs || !snapshot.runs.length) {
        bar.hidden = true;
        return;
      }
      bar.hidden = false;
      const now = Date.now();
      const rows = snapshot.runs.map((r) => {
        const doneList = Array.isArray(r.completedSteps) ? r.completedSteps : [];
        const rem = r.recoveryDeadlineAt ? Math.max(0, Math.ceil((r.recoveryDeadlineAt - now) / 1000)) : null;
        const timerTxt = rem !== null ? `${rem} sn kaldı` : 'Oyuna bağlanınca sayaç başlar';
        const stepSummary = `Tamamlanan: ${doneList.length} adım · Sırada: Adım ${Number(r.stepIndex || 0) + 1}${r.totalSteps ? `/${r.totalSteps}` : ''}`;
        const partyHint = r.groupName && r.autoRejoinOnRestart ? ` · Süre dolunca: "${r.groupName}" partisine dön` : '';
        return `<div style="display:flex;justify-content:space-between;align-items:center;gap:10px;padding:6px 10px;margin-top:6px;border:1px solid var(--gold-line);border-radius:4px;background:rgba(12,22,21,.75);flex-wrap:wrap">
          <div>
            <strong style="color:#fff4d6">${escapeHtml(r.characterName || r.player)}</strong>
            <span class="muted small">(${escapeHtml(r.manager)})</span>
            — <strong>${escapeHtml(r.templateName || r.templateId)}</strong>
            <span class="muted small">· ${escapeHtml(stepSummary)}${escapeHtml(partyHint)}</span>
          </div>
          <div style="display:flex;align-items:center;gap:6px">
            <span style="color:var(--warn);font-weight:600;font-size:12px">${escapeHtml(timerTxt)}</span>
            <button type="button" class="btn btn-sm btn-primary" data-rec-act="resume" data-rec-id="${escapeHtml(r.id)}">Devam Et</button>
            <button type="button" class="btn btn-sm btn-danger" data-rec-act="cancel" data-rec-id="${escapeHtml(r.id)}">İptal Et</button>
          </div>
        </div>`;
      }).join('');

      bar.innerHTML = `
        <div style="display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap">
          <div>
            <strong style="color:var(--gold-bright)">⚠ Kurtarma Bekleyen Görevler (${snapshot.runs.length})</strong>
            <span class="muted small"> — Talimat gelmezse süre sonunda kalan görevler iptal edilir ve karakterler partilerine döner.</span>
          </div>
          <div style="display:flex;gap:6px">
            <button type="button" class="btn btn-sm btn-primary" data-rec-all="resume">Tümünü Devam Ettir</button>
            <button type="button" class="btn btn-sm btn-danger" data-rec-all="cancel">Tümünü İptal Et &amp; Partiye Dön</button>
          </div>
        </div>
        ${rows}`;
    }

    async function poll() {
      try {
        snapshot = await api('GET', '/api/recovery');
        renderBar();
      } catch { /* sessiz */ }
    }

    bar.addEventListener('click', async (e) => {
      const btnOne = e.target.closest('[data-rec-act]');
      const btnAll = e.target.closest('[data-rec-all]');
      if (!btnOne && !btnAll) return;
      try {
        const body = btnAll
          ? { action: btnAll.dataset.recAll, all: true }
          : { action: btnOne.dataset.recAct, runId: btnOne.dataset.recId };
        await api('POST', '/api/recovery/decide', body);
        toast(body.action === 'resume' ? 'Görev(ler) devam ettiriliyor' : 'Görev(ler) iptal edildi', 'ok');
        await poll();
      } catch (err) {
        toast(err.message, 'error');
      }
    });

    poll();
    setInterval(() => { if (snapshot.runs?.length) renderBar(); }, 1000);
    setInterval(() => { poll(); }, 4000);
  }

  return {
    $, escapeHtml, api, toast,
    formatDate, formatBytes, formatNumber, formatDuration, dateInputToMs, msToDateInput,
    modal, confirm: confirmBox, prompt: promptBox, alert: alertBox, messageBox,
    init,
  };
})();
