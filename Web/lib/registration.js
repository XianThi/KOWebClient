'use strict';

// Modüler Yarı-Otomatik Hesap Kayıt, temp.tf E-posta Doğrulama ve Oyun İçi Irk/Job Oluşturma Servisi
// - HTTP/Proxy katmanı: ./proxy-fetch (Direct / HTTP CONNECT / WARP / SOCKS5 / SOCKS4a)
// - Geçici e-posta katmanı: ./temp-mail (TempTfClient)
// - CAPTCHA görseli kullanıcıya panelde gösterilir ve kod kullanıcı tarafından elle girilir.
// - Tüm oturumlar SQLite registration_sessions tablosunda kalıcı saklanır.

const crypto = require('crypto');
const { proxyFetch, resolveProxyConfig } = require('./proxy-fetch');
const { TempTfClient } = require('./temp-mail');

const REGISTER_URL = 'https://mykoretro.com/register.php';
const CAPTCHA_URL = 'https://mykoretro.com/captcha.php';

const NATION_LABELS = { 1: 'Karus', 2: 'El Morad' };
const JOB_META = {
  warrior: { label: 'Warrior', classIds: { 1: 101, 2: 201 }, primaryStatIdx: 0 }, // STR
  rogue:   { label: 'Rogue',   classIds: { 1: 102, 2: 202 }, primaryStatIdx: 2 }, // DEX
  mage:    { label: 'Mage',    classIds: { 1: 103, 2: 203 }, primaryStatIdx: 4 }, // MP/INT
  priest:  { label: 'Priest',  classIds: { 1: 104, 2: 204 }, primaryStatIdx: 3 }, // INT
};

function randomAlnum(len) {
  const chars = 'abcdefghjkmnpqrstuvwxyz23456789';
  const bytes = crypto.randomBytes(len);
  let out = '';
  for (let i = 0; i < len; i++) out += chars[bytes[i] % chars.length];
  return out;
}

function randomAccountName() {
  const letters = 'abcdefghjkmnpqrstuvwxyz';
  const b = crypto.randomBytes(1);
  return letters[b[0] % letters.length] + randomAlnum(9);
}

function randomPassword() {
  const upper = 'ABCDEFGHJKLMNPQRSTUVWXYZ';
  const lower = 'abcdefghjkmnpqrstuvwxyz';
  const digits = '23456789';
  const all = upper + lower + digits;
  const b = crypto.randomBytes(10);
  return upper[b[0] % upper.length]
    + lower[b[1] % lower.length]
    + digits[b[2] % digits.length]
    + Array.from(b.slice(3, 10), (x) => all[x % all.length]).join('');
}

function randomHwid() {
  const hex = crypto.randomBytes(16).toString('hex');
  return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 32)}`;
}

function mergeCookies(setCookies, prev = '') {
  const map = new Map();
  if (prev) {
    for (const part of prev.split(';')) {
      const eq = part.indexOf('=');
      if (eq > 0) map.set(part.slice(0, eq).trim(), part.slice(eq + 1).trim());
    }
  }
  for (const sc of setCookies || []) {
    const first = String(sc || '').split(';')[0];
    const eq = first.indexOf('=');
    if (eq > 0) map.set(first.slice(0, eq).trim(), first.slice(eq + 1).trim());
  }
  return [...map.entries()].map(([k, v]) => `${k}=${v}`).join('; ');
}

function extractHidden(html, name) {
  const re = new RegExp(`<input[^>]*name=["']${name}["'][^>]*value=["']([^"']*)["']|<input[^>]*value=["']([^"']*)["'][^>]*name=["']${name}["']`, 'i');
  const m = html.match(re);
  return m ? (m[1] ?? m[2] ?? '') : '';
}

function stripTags(html) {
  return String(html || '')
    .replace(/<script[\s\S]*?<\/script>/gi, ' ')
    .replace(/<style[\s\S]*?<\/style>/gi, ' ')
    .replace(/<[^>]+>/g, ' ')
    .replace(/&nbsp;/gi, ' ')
    .replace(/&amp;/gi, '&')
    .replace(/&#039;/gi, "'")
    .replace(/&quot;/gi, '"')
    .replace(/\s+/g, ' ')
    .trim();
}

function extractMykoError(html) {
  const patterns = [
    /<p[^>]*class=["'][^"']*(?:textred2|textred|alert--err|error|err)[^"']*["'][^>]*>([\s\S]*?)<\/p>/i,
    /<div[^>]*class=["'][^"']*(?:textred2|textred|alert--err|alert--danger|error|form__error|msg--err)[^"']*["'][^>]*>([\s\S]*?)<\/div>/i,
    /<ul[^>]*class=["'][^"']*(?:errors|alert)[^"']*["'][^>]*>([\s\S]*?)<\/ul>/i,
  ];
  for (const re of patterns) {
    const m = html.match(re);
    if (m && m[1]) {
      const txt = stripTags(m[1]);
      if (txt) return txt.slice(0, 300);
    }
  }
  return '';
}

class RegistrationService {
  constructor({ repo, hub, access, warp = null, mailClient = null }) {
    this.repo = repo;
    this.hub = hub;
    this.access = access;
    this.warp = warp;
    this.mail = mailClient || new TempTfClient();
    this.sessions = new Map();
    this.localAccount = Object.freeze({ id: null, username: 'Yerel', role: 'admin', planId: null, maxPlayers: null, expiresAt: null, disabled: false });

    if (hub?.statusHooks) {
      hub.statusHooks.push((managerName, status) => this.onStatus(managerName, status));
    }
    this.restorePersisted();
  }

  restorePersisted() {
    if (!this.repo?.registrationSessions) return;
    for (const row of this.repo.registrationSessions()) {
      const s = {
        id: row.id,
        phase: row.phase || 'error',
        email: row.email || '',
        account: row.account || '',
        password: row.password || '',
        characterName: row.characterName || row.account || '',
        nation: Number(row.nation) === 2 ? 2 : 1,
        job: JOB_META[row.job] ? row.job : 'warrior',
        serverId: row.serverId || '',
        manager: row.manager || '',
        proxyId: row.proxyId || '',
        registerProxyId: row.registerProxyId || '',
        mailProxyId: row.mailProxyId || '',
        autoCreateInGame: !!row.autoCreateInGame,
        cookie: '',
        csrf: '',
        nonce: '',
        captchaDataUrl: '',
        verifyUrl: row.verifyUrl || '',
        gameAccountId: row.gameAccountId || '',
        error: row.error || '',
        logs: Array.isArray(row.logs) ? [...row.logs] : [],
        pollTimer: null,
        pollAttempts: 0,
        inGameSent: new Set(),
        createdAt: row.createdAt ? new Date(row.createdAt).getTime() : Date.now(),
        updatedAt: row.updatedAt ? new Date(row.updatedAt).getTime() : Date.now(),
        persisted: true,
      };
      if (s.phase === 'awaiting_captcha' || s.phase === 'submitting') {
        s.phase = 'error';
        s.error = 'Oturum tamamlanmadan sunucu yeniden başlatıldı';
      }
      this.sessions.set(s.id, s);
      if (s.phase === 'waiting_email') {
        this.pushLog(s, 'Bekleyen e-posta doğrulaması otomatik olarak yeniden başlatıldı.');
        this.startEmailPolling(s);
      }
    }
  }

  persist(s) {
    if (!this.repo?.createRegistrationSession) return;
    const data = {
      phase: s.phase,
      email: s.email,
      account: s.account,
      password: s.password,
      characterName: s.characterName,
      nation: s.nation,
      job: s.job,
      serverId: s.serverId,
      manager: s.manager,
      proxyId: s.proxyId,
      registerProxyId: s.registerProxyId || '',
      mailProxyId: s.mailProxyId || '',
      autoCreateInGame: !!s.autoCreateInGame,
      verifyUrl: s.verifyUrl || '',
      gameAccountId: s.gameAccountId || '',
      error: s.error || '',
      logs: s.logs || [],
    };
    try {
      if (s.persisted && this.repo.findRegistrationSession(s.id)) {
        this.repo.updateRegistrationSession(s.id, data);
      } else {
        this.repo.createRegistrationSession({ id: s.id, ...data });
        s.persisted = true;
      }
    } catch { /* yoksay */ }
  }

  close() {
    for (const s of this.sessions.values()) {
      if (s.pollTimer) clearInterval(s.pollTimer);
      s.pollTimer = null;
    }
  }

  pushLog(s, text) {
    s.updatedAt = Date.now();
    s.logs.push(`[${new Date().toLocaleTimeString('tr-TR')}] ${text}`);
    if (s.logs.length > 40) s.logs.shift();
  }

  publicView(s) {
    return {
      sessionId: s.id,
      phase: s.phase,
      email: s.email,
      account: s.account,
      password: s.password,
      characterName: s.characterName,
      nation: s.nation,
      nationName: NATION_LABELS[s.nation] || '',
      job: s.job,
      jobName: JOB_META[s.job]?.label || '',
      serverId: s.serverId,
      manager: s.manager,
      proxyId: s.proxyId,
      registerProxyId: s.registerProxyId || '',
      mailProxyId: s.mailProxyId || '',
      autoCreateInGame: s.autoCreateInGame,
      captchaDataUrl: s.captchaDataUrl,
      verifyUrl: s.verifyUrl,
      gameAccountId: s.gameAccountId,
      error: s.error,
      logs: s.logs,
    };
  }

  async resolveProxy(proxyId) {
    return resolveProxyConfig(this.repo, this.warp, proxyId);
  }

  async fetchRegisterPage(prevCookie = '', proxy = null) {
    const res = await proxyFetch(REGISTER_URL, {
      headers: prevCookie ? { Cookie: prevCookie } : {},
      proxy,
    });
    if (!res.ok) throw new Error(`register.php açılamadı (HTTP ${res.status})`);
    const html = res.text();
    const cookie = mergeCookies(res.setCookies, prevCookie);
    const csrf = extractHidden(html, 'csrf');
    const nonce = extractHidden(html, 'nonce');
    if (!csrf || !nonce) throw new Error('register.php form tokenları (csrf/nonce) alınamadı');
    return { cookie, csrf, nonce, html };
  }

  async fetchCaptchaImage(cookie, proxy = null) {
    const res = await proxyFetch(`${CAPTCHA_URL}?_=${Date.now()}`, {
      headers: { Cookie: cookie, Referer: REGISTER_URL },
      proxy,
    });
    if (!res.ok) throw new Error(`CAPTCHA görseli alınamadı (HTTP ${res.status})`);
    const mime = String(res.headers['content-type'] || 'image/png').split(';')[0].trim();
    return `data:${mime};base64,${res.bodyBuffer.toString('base64')}`;
  }

  async startSession(body = {}) {
    const nation = Number(body.nation) === 2 ? 2 : 1;
    const job = JOB_META[body.job] ? body.job : 'warrior';
    const autoCreds = body.autoCredentials !== false;
    const rawAcc = autoCreds ? '' : String(body.account || '').replace(/[^a-zA-Z0-9]/g, '').slice(0, 18);
    const account = rawAcc.length >= 3 ? rawAcc : randomAccountName();
    const rawPass = autoCreds ? '' : String(body.password || '').replace(/\s+/g, '').slice(0, 11);
    const password = rawPass.length >= 6 ? rawPass : randomPassword();
    const rawChar = autoCreds ? '' : String(body.characterName || '').replace(/[^a-zA-Z0-9]/g, '').slice(0, 20);
    const characterName = rawChar.length >= 3 ? rawChar : account;

    const registerProxyId = String(body.registerProxyId || '');
    const mailProxyId = String(body.mailProxyId || '');
    const [regProxy, mailProxy] = await Promise.all([
      this.resolveProxy(registerProxyId),
      this.resolveProxy(mailProxyId),
    ]);

    const email = await this.mail.createAddress({ proxy: mailProxy });
    const page = await this.fetchRegisterPage('', regProxy);
    const captchaDataUrl = await this.fetchCaptchaImage(page.cookie, regProxy);

    const id = crypto.randomUUID();
    const session = {
      id,
      phase: 'awaiting_captcha',
      email,
      account,
      password,
      characterName,
      nation,
      job,
      serverId: String(body.serverId || ''),
      manager: String(body.manager || ''),
      proxyId: String(body.proxyId || ''),
      registerProxyId,
      mailProxyId,
      autoCreateInGame: !!body.autoCreateInGame,
      cookie: page.cookie,
      csrf: page.csrf,
      nonce: page.nonce,
      captchaDataUrl,
      verifyUrl: '',
      gameAccountId: '',
      error: '',
      logs: [],
      pollTimer: null,
      pollAttempts: 0,
      inGameSent: new Set(),
      createdAt: Date.now(),
      updatedAt: Date.now(),
      persisted: false,
    };
    const regProxyName = registerProxyId ? (this.repo?.findProxy?.(registerProxyId)?.name || 'proxy') : 'doğrudan';
    const mailProxyName = mailProxyId ? (this.repo?.findProxy?.(mailProxyId)?.name || 'proxy') : 'doğrudan';
    this.pushLog(session, `temp.tf e-posta alındı (${mailProxyName}): ${email}`);
    this.pushLog(session, `Kayıt formu hazır (${regProxyName}): ${account} · ${NATION_LABELS[nation]} ${JOB_META[job].label}`);
    this.sessions.set(id, session);
    this.persist(session);
    return this.publicView(session);
  }

  getSession(sessionId) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı veya süresi doldu');
    return this.publicView(s);
  }

  listSessions() {
    return [...this.sessions.values()]
      .sort((a, b) => b.updatedAt - a.updatedAt)
      .map((s) => this.publicView(s));
  }

  deleteSession(sessionId) {
    const s = this.sessions.get(sessionId);
    if (s?.pollTimer) clearInterval(s.pollTimer);
    this.sessions.delete(sessionId);
    try { this.repo?.deleteRegistrationSession?.(sessionId); } catch { /* yoksay */ }
    return { ok: true };
  }

  clearFinished() {
    let removed = 0;
    for (const [id, s] of [...this.sessions.entries()]) {
      if (['done', 'error', 'skipped'].includes(s.phase)) {
        this.deleteSession(id);
        removed++;
      }
    }
    return { ok: true, removed };
  }

  async refreshCaptcha(sessionId) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');
    const regProxy = await this.resolveProxy(s.registerProxyId);
    s.captchaDataUrl = await this.fetchCaptchaImage(s.cookie, regProxy);
    s.error = '';
    this.pushLog(s, 'CAPTCHA görseli yenilendi.');
    return this.publicView(s);
  }

  async submitRegistration(sessionId, body = {}) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');

    const captcha = String(body.captcha || '').trim();
    if (!captcha) throw new Error('Lütfen görseldeki CAPTCHA kodunu girin');

    if (body.account) {
      const acc = String(body.account).replace(/[^a-zA-Z0-9]/g, '').slice(0, 18);
      if (acc.length < 3) throw new Error('Hesap adı 3-18 karakter (harf ve rakam) olmalı');
      s.account = acc;
    }
    if (body.password) {
      const pw = String(body.password).replace(/\s+/g, '').slice(0, 11);
      if (pw.length < 6) throw new Error('Şifre 6-11 karakter, boşluksuz olmalı');
      s.password = pw;
    }
    if (body.characterName) {
      const cn = String(body.characterName).replace(/[^a-zA-Z0-9]/g, '').slice(0, 20);
      if (cn.length >= 3) s.characterName = cn;
    }
    if (body.nation !== undefined) s.nation = Number(body.nation) === 2 ? 2 : 1;
    if (body.job && JOB_META[body.job]) s.job = body.job;
    if (body.serverId !== undefined) s.serverId = String(body.serverId || '');
    if (body.manager !== undefined) s.manager = String(body.manager || '');
    if (body.proxyId !== undefined) s.proxyId = String(body.proxyId || '');
    if (body.autoCreateInGame !== undefined) s.autoCreateInGame = !!body.autoCreateInGame;

    const regProxy = await this.resolveProxy(s.registerProxyId);
    s.phase = 'submitting';
    s.error = '';
    this.pushLog(s, `Kayıt gönderiliyor: ${s.account} (${s.email})...`);

    const form = new URLSearchParams({
      csrf: s.csrf,
      nonce: s.nonce,
      account: s.account,
      password: s.password,
      password2: s.password,
      email: s.email,
      website: '',
      captcha,
      rules: '1',
    });

    const res = await proxyFetch(REGISTER_URL, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/x-www-form-urlencoded',
        Cookie: s.cookie,
        Referer: REGISTER_URL,
        Origin: 'https://mykoretro.com',
      },
      body: form.toString(),
      proxy: regProxy,
    });
    s.cookie = mergeCookies(res.setCookies, s.cookie);
    const html = res.text();

    const stillHasForm = /id=["']reg-captcha["']/i.test(html);
    const errText = extractMykoError(html);
    if (stillHasForm || errText) {
      s.phase = 'awaiting_captcha';
      s.error = errText || 'Kayıt kabul edilmedi (CAPTCHA hatalı veya hesap/e-posta kullanımda olabilir)';
      const newCsrf = extractHidden(html, 'csrf');
      const newNonce = extractHidden(html, 'nonce');
      if (newCsrf) s.csrf = newCsrf;
      if (newNonce) s.nonce = newNonce;
      try {
        s.captchaDataUrl = await this.fetchCaptchaImage(s.cookie, regProxy);
      } catch { /* yoksay */ }
      this.pushLog(s, `Kayıt reddedildi: ${s.error}`);
      this.persist(s);
      return this.publicView(s);
    }

    s.phase = 'waiting_email';
    this.pushLog(s, 'Kayıt formu kabul edildi! temp.tf gelen kutusu doğrulama e-postası için dinleniyor...');
    this.persist(s);
    this.startEmailPolling(s);
    return this.publicView(s);
  }

  startEmailPolling(s) {
    if (s.pollTimer) clearInterval(s.pollTimer);
    s.pollAttempts = 0;
    const tick = async () => {
      if (s.phase !== 'waiting_email') {
        if (s.pollTimer) clearInterval(s.pollTimer);
        s.pollTimer = null;
        return;
      }
      s.pollAttempts++;
      try {
        const found = await this.checkEmailNow(s.id, false);
        if (found) {
          if (s.pollTimer) clearInterval(s.pollTimer);
          s.pollTimer = null;
          return;
        }
      } catch (err) {
        this.pushLog(s, `E-posta kontrol hatası: ${err.message}`);
      }
      if (s.pollAttempts >= 30) {
        if (s.pollTimer) clearInterval(s.pollTimer);
        s.pollTimer = null;
        s.error = 'Doğrulama e-postası henüz gelmedi. "Mail Kontrol" ile dilediğiniz zaman tekrar kontrol edebilirsiniz.';
        this.pushLog(s, s.error);
        this.persist(s);
      }
    };
    setTimeout(tick, 2500);
    s.pollTimer = setInterval(tick, 4000);
    s.pollTimer.unref?.();
  }

  async saveToGameAccounts(s, noteSuffix = 'Doğrulandı') {
    const server = s.serverId ? this.repo.findServer(s.serverId) : null;
    let hwid = randomHwid();
    for (let i = 0; i < 10; i++) {
      if (!this.repo.findGameAccountBy('hwid', hwid)) break;
      hwid = randomHwid();
    }
    const existing = this.repo.findGameAccountBy('account', s.account);
    const accData = {
      account: s.account,
      password: s.password,
      hwid,
      useragent: 'KO-Clientless/1.0',
      label: `${NATION_LABELS[s.nation]} ${JOB_META[s.job].label}`,
      description: `temp.tf: ${s.email} · ${noteSuffix}`,
      isActive: true,
      serverName: server?.name || '',
      channelName: '',
      characterName: s.characterName,
    };
    const saved = existing
      ? await this.repo.updateGameAccount(existing.id, accData)
      : await this.repo.createGameAccount(accData);
    s.gameAccountId = saved.id;
    this.pushLog(s, `Hesap veritabanına kaydedildi (game_accounts): ${saved.account}`);
    this.persist(s);
    return saved;
  }

  async saveAccountManual(sessionId) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');
    await this.saveToGameAccounts(s, s.verifyUrl ? 'Doğrulandı' : 'Manuel kaydedildi');
    return this.publicView(s);
  }

  async checkEmailNow(sessionId, manual = false) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');
    if (s.phase !== 'waiting_email') return false;

    const mailProxy = await this.resolveProxy(s.mailProxyId);
    const inbox = await this.mail.checkInbox(s.email, { proxy: mailProxy });
    if (!inbox.ok) {
      if (manual) {
        s.error = `temp.tf yanıt vermedi (HTTP ${inbox.status})`;
        this.pushLog(s, s.error);
        this.persist(s);
      }
      return false;
    }
    if (!inbox.verifyUrl) {
      if (manual) {
        s.error = '';
        this.pushLog(s, `temp.tf kontrol edildi: ${inbox.messages.length} mesaj var, doğrulama bağlantısı henüz yok.`);
        this.persist(s);
      }
      return false;
    }

    s.phase = 'verifying_email';
    s.error = '';
    s.verifyUrl = inbox.verifyUrl;
    this.pushLog(s, `Doğrulama bağlantısı bulundu, onaylanıyor: ${inbox.verifyUrl}`);
    this.persist(s);

    const regProxy = await this.resolveProxy(s.registerProxyId);
    const vr = await proxyFetch(inbox.verifyUrl, { proxy: regProxy });
    const vText = stripTags(vr.text()).slice(0, 200);
    this.pushLog(s, `E-posta doğrulama yanıtı (HTTP ${vr.status}): ${vText || 'OK'}`);

    await this.saveToGameAccounts(s, 'Doğrulandı');

    if (s.autoCreateInGame && s.manager && s.serverId) {
      await this.beginInGameCreation(s);
    } else {
      s.phase = 'done';
      this.pushLog(s, 'Kayıt ve e-posta doğrulama tamamlandı!');
      this.persist(s);
    }
    return true;
  }

  async beginInGameCreation(s) {
    s.phase = 'creating_character';
    this.pushLog(s, `Oyuna giriş ve ${NATION_LABELS[s.nation]} / ${JOB_META[s.job].label} karakter oluşturma başlatılıyor (${s.manager})...`);
    this.persist(s);
    try {
      let pairing = this.repo.characters().find((c) => c.manager === s.manager && c.name.toLowerCase() === s.account.toLowerCase());
      if (!pairing) {
        pairing = await this.repo.createCharacter({
          accountId: null,
          gameAccountId: s.gameAccountId,
          serverId: s.serverId,
          name: s.account,
          proxyId: s.proxyId || null,
          note: `${NATION_LABELS[s.nation]} ${JOB_META[s.job].label}`,
          manager: s.manager,
          activeProxyId: null,
        });
      }
      const res = await this.access.dispatchCommand(this.localAccount, {
        manager: s.manager,
        command: 'player.login',
        args: { name: s.account },
      });
      if (!res?.ok) throw new Error(res?.error || 'Oyuna giriş başlatılamadı');
    } catch (err) {
      s.phase = 'done';
      s.error = `Hesap doğrulandı ve kaydedildi, ancak otomatik giriş başlatılamadı: ${err.message}`;
      this.pushLog(s, s.error);
      this.persist(s);
    }
  }

  onStatus(managerName, status) {
    const players = Array.isArray(status?.players) ? status.players : [];
    for (const s of this.sessions.values()) {
      if (s.phase !== 'creating_character' || s.manager !== managerName) continue;
      const p = players.find((x) => String(x.name || '').toLowerCase() === s.account.toLowerCase());
      if (!p) continue;

      if (p.stage === 'InGame') {
        s.phase = 'done';
        this.pushLog(s, `Karakter (${s.characterName}) oluşturuldu ve oyuna giriş yaptı!`);
        this.persist(s);
        continue;
      }

      const step = p.loginStep || '';
      const choices = p.choices || {};

      if (step === 'ServerSelect' && Array.isArray(choices.servers) && choices.servers.length > 0 && !s.inGameSent.has('server')) {
        s.inGameSent.add('server');
        const idx = choices.servers[0].index;
        this.pushLog(s, `Sunucu seçiliyor: ${choices.servers[0].server} / ${choices.servers[0].channel}`);
        this.hub.sendCommand(managerName, 'player.selectServer', { name: p.name, index: idx }).catch(() => {});
      } else if (step === 'NationSelect' && !choices.creation?.pending && !s.inGameSent.has('nation')) {
        s.inGameSent.add('nation');
        this.pushLog(s, `Irk seçiliyor: ${NATION_LABELS[s.nation]} (${s.nation})`);
        this.hub.sendCommand(managerName, 'player.selectNation', { name: p.name, nation: s.nation }).catch(() => {});
      } else if (step === 'CharacterSelect' && !choices.creation?.pending) {
        const existingChar = (choices.characters || []).find((c) => c.name);
        if (existingChar && !s.inGameSent.has('selectChar')) {
          s.inGameSent.add('selectChar');
          this.pushLog(s, `Karakter seçiliyor: ${existingChar.name} (slot ${existingChar.slot})`);
          this.hub.sendCommand(managerName, 'player.selectCharacter', { name: p.name, slot: existingChar.slot }).catch(() => {});
        } else if (!existingChar && !s.inGameSent.has('createChar')) {
          const creationChoices = choices.creation?.choices || [];
          const wantedClassId = JOB_META[s.job].classIds[s.nation];
          const row = creationChoices.find((r) => Number(r.nation) === s.nation && Number(r.classId) === wantedClassId)
            || creationChoices.find((r) => Number(r.nation) === s.nation);
          if (row) {
            s.inGameSent.add('createChar');
            const attrs = Array.isArray(row.minimumAttributes) ? row.minimumAttributes.map(Number) : [60, 60, 60, 60, 60];
            const bonus = Number(row.bonusPoints || 0);
            const primaryIdx = JOB_META[s.job].primaryStatIdx;
            if (bonus > 0 && attrs[primaryIdx] !== undefined) attrs[primaryIdx] += bonus;
            const payload = {
              slot: 0,
              name: s.characterName,
              race: Number(row.race),
              classId: Number(row.classId),
              face: Number(row.face?.min ?? 0),
              hair: Number(row.hairStyle?.min ?? 0),
              attributes: attrs,
            };
            this.pushLog(s, `Karakter oluşturuluyor: ${payload.name} (class=${payload.classId}, race=${payload.race})`);
            this.hub.sendCommand(managerName, 'player.createCharacter', { name: p.name, character: payload }).catch(() => {});
          }
        }
      }
    }
  }
}

module.exports = { RegistrationService, NATION_LABELS, JOB_META };
