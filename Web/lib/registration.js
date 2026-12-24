'use strict';

// Modüler Yarı-Otomatik Hesap Kayıt, temp.tf E-posta Doğrulama ve Oyun İçi Irk/Job Oluşturma Servisi
// - HTTP/Proxy katmanı: ./proxy-fetch (Direct / HTTP CONNECT / WARP / SOCKS5 / SOCKS4a)
// - Geçici e-posta katmanı: ./temp-mail (TempTfClient)
// - CAPTCHA görseli panelde gösterilir; istenirse yerel OCR servisi (captcha-ocr) ile otomatik çözülür.
// - Tüm oturumlar SQLite registration_sessions tablosunda kalıcı saklanır.

const crypto = require('crypto');
const { proxyFetch, resolveProxyConfig, randomUserAgent } = require('./proxy-fetch');
const { TempTfClient } = require('./temp-mail');
const { solveDataUrl, health: ocrHealth, CODE_RE, resolveUrl: resolveOcrUrl } = require('./captcha-ocr');

const REGISTER_URL = 'https://mykoretro.com/register.php';
const CAPTCHA_URL = 'https://mykoretro.com/captcha.php';

// Otomatik CAPTCHA çözme eşikleri (yerel OCR servisi kalibre edilmiş değerleriyle uyumlu)
const OCR_MIN_CONF = 0.90;      // minCharacterConfidence alt sınırı
const OCR_MIN_MARGIN = 0.10;    // en belirsiz karakterin ikinci adaya olan farkı
const OCR_MAX_ATTEMPTS = 4;     // oturum başına toplam OCR/gönderim denemesi
const OCR_RETRY_DELAY_MS = 2500; // reddedilen denemeden sonra bekleme (WAF/rate-limit)
// Site reddi CAPTCHA kaynaklı değilse (hesap/e-posta çakışması) denemeyi tekrarlamayız
const CAPTCHA_REJECT_RE = /captcha|g[üu]venlik kodu|do[ğg]rulama kodu|kod hatal[ıi]|yanl[ıi][şs]/i;
const NON_CAPTCHA_REJECT_RE = /kullan[ıi]mda|kullan[ıi]l[ıi]yor|zaten|mevcut|e-?posta|hesap ad[ıi]|already/i;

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
        autoCaptcha: !!row.autoCaptcha,
        captchaAttempts: Number(row.captchaAttempts) || 0,
        captchaCode: row.captchaCode || '',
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
        autoBusy: false,
        createdAt: row.createdAt ? new Date(row.createdAt).getTime() : Date.now(),
        updatedAt: row.updatedAt ? new Date(row.updatedAt).getTime() : Date.now(),
        persisted: true,
      };
      if (s.phase === 'awaiting_captcha' || s.phase === 'submitting' || s.phase === 'solving_captcha') {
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
      autoCaptcha: !!s.autoCaptcha,
      captchaAttempts: Number(s.captchaAttempts) || 0,
      captchaCode: s.captchaCode || '',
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
      autoCaptcha: !!s.autoCaptcha,
      captchaAttempts: Number(s.captchaAttempts) || 0,
      captchaCode: s.captchaCode || '',
      captchaBusy: !!s.autoBusy,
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

  async fetchRegisterPage(prevCookie = '', proxy = null, userAgent = '') {
    const headers = {};
    if (prevCookie) headers.Cookie = prevCookie;
    if (userAgent) headers['User-Agent'] = userAgent;
    const res = await proxyFetch(REGISTER_URL, {
      headers,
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

  async fetchCaptchaImage(cookie, proxy = null, userAgent = '') {
    const headers = { Cookie: cookie, Referer: REGISTER_URL };
    if (userAgent) headers['User-Agent'] = userAgent;
    const res = await proxyFetch(`${CAPTCHA_URL}?_=${Date.now()}`, {
      headers,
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
    const autoCaptcha = body.autoCaptcha === true;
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

    const userAgent = randomUserAgent();
    const email = await this.mail.createAddress({ proxy: mailProxy });
    const page = await this.fetchRegisterPage('', regProxy, userAgent);
    const captchaDataUrl = await this.fetchCaptchaImage(page.cookie, regProxy, userAgent);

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
      userAgent,
      autoCreateInGame: !!body.autoCreateInGame,
      autoCaptcha,
      captchaAttempts: 0,
      captchaCode: '',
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
    if (autoCaptcha) this.startAutoCaptcha(session);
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
    // Her yenilemede register.php'den taze csrf ve nonce al (eski tokenları sabit tutma)
    const page = await this.fetchRegisterPage(s.cookie, regProxy, s.userAgent);
    s.cookie = page.cookie;
    s.csrf = page.csrf;
    s.nonce = page.nonce;
    s.captchaDataUrl = await this.fetchCaptchaImage(s.cookie, regProxy, s.userAgent);
    s.error = '';
    this.pushLog(s, 'Yeni csrf/nonce ve CAPTCHA görseli alındı.');
    return this.publicView(s);
  }

  // ---------------------------------------------------------------- Otomatik CAPTCHA (yerel OCR)
  delay(ms) {
    return new Promise((resolve) => { setTimeout(resolve, ms); });
  }

  async ocrStatus() {
    const url = resolveOcrUrl();
    const ok = await ocrHealth({ url, force: true });
    return { ok, url };
  }

  setAutoCaptcha(sessionId, enabled) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');
    s.autoCaptcha = !!enabled;
    this.pushLog(s, `CAPTCHA otomatik çözme ${s.autoCaptcha ? 'açıldı' : 'kapatıldı'}.`);
    this.persist(s);
    if (s.autoCaptcha && !s.autoBusy && s.phase === 'awaiting_captcha') this.startAutoCaptcha(s);
    return this.publicView(s);
  }

  autoSolve(sessionId) {
    const s = this.sessions.get(sessionId);
    if (!s) throw new Error('Kayıt oturumu bulunamadı');
    if (s.autoBusy) return this.publicView(s);
    if (s.phase !== 'awaiting_captcha' && s.phase !== 'solving_captcha') {
      throw new Error('Bu oturum CAPTCHA aşamasında değil');
    }
    s.autoCaptcha = true;
    s.captchaAttempts = 0;
    this.startAutoCaptcha(s);
    return this.publicView(s);
  }

  // Arka plan görevi: HTTP yanıtını bloklamadan çözme + gönderim döngüsünü başlatır
  startAutoCaptcha(s) {
    if (s.autoBusy) return;
    s.autoCaptcha = true;
    s.autoBusy = true;
    s.phase = 'solving_captcha';
    s.error = '';
    this.pushLog(s, 'CAPTCHA otomatik çözülüyor (yerel OCR servisi).');
    this.persist(s);
    this.runAutoCaptcha(s).catch((err) => {
      s.autoBusy = false;
      s.phase = 'awaiting_captcha';
      s.error = `OCR hatası: ${err.message}`;
      this.pushLog(s, s.error);
      this.persist(s);
    });
  }

  // Tek görseli çözüp eşiklerle değerlendirir: { ok, code, confidence, margin, reason }
  async solveCaptchaImage(s) {
    const result = await solveDataUrl(s.captchaDataUrl, { url: resolveOcrUrl() });
    const confidence = Math.min(
      Number(result.minCharacterConfidence || 0),
      Number(result.confidence || 0),
    );
    const margin = Number.isFinite(result.minMargin) ? Number(result.minMargin) : 0;
    if (!CODE_RE.test(result.code)) {
      return {
        ok: false,
        code: result.code,
        confidence,
        margin,
        reason: `OCR kodu beklenen 5 karakterlik alfabeye uymuyor (${result.code || 'boş'})`,
      };
    }
    if (confidence < OCR_MIN_CONF || margin < OCR_MIN_MARGIN) {
      return {
        ok: false,
        code: result.code,
        confidence,
        margin,
        reason: `OCR güveni düşük (güven ${confidence.toFixed(3)} / eşik ${OCR_MIN_CONF}, fark ${margin.toFixed(3)} / eşik ${OCR_MIN_MARGIN})`,
      };
    }
    return { ok: true, code: result.code, confidence, margin, method: result.method };
  }

  async runAutoCaptcha(s) {
    const sessionId = s.id;
    try {
      if (!(await ocrHealth({ url: resolveOcrUrl() }))) {
        s.phase = 'awaiting_captcha';
        s.error = `CAPTCHA OCR servisi erişilemiyor (${resolveOcrUrl()}); kodu elle girin`;
        this.pushLog(s, s.error);
        return;
      }
      const regProxy = await this.resolveProxy(s.registerProxyId);
      while (s.captchaAttempts < OCR_MAX_ATTEMPTS) {
        if (!['solving_captcha', 'awaiting_captcha', 'submitting'].includes(s.phase)) break;
        if (!s.captchaDataUrl) {
          s.captchaDataUrl = await this.fetchCaptchaImage(s.cookie, regProxy, s.userAgent);
        }
        s.captchaAttempts++;
        const attempt = s.captchaAttempts;
        s.phase = 'solving_captcha';
        s.error = '';

        let solved;
        try {
          solved = await this.solveCaptchaImage(s);
        } catch (err) {
          this.pushLog(s, `Deneme ${attempt}: OCR hatası — ${err.message}`);
          s.error = `OCR servisi hatası: ${err.message}`;
          s.captchaDataUrl = '';
          s.captchaCode = '';
          this.persist(s);
          await this.delay(OCR_RETRY_DELAY_MS);
          continue;
        }

        if (!solved.ok) {
          this.pushLog(s, `Deneme ${attempt}: ${solved.reason} — yeni görsel isteniyor.`);
          s.error = solved.reason;
          s.captchaCode = '';
          s.captchaDataUrl = '';
          this.persist(s);
          await this.delay(OCR_RETRY_DELAY_MS);
          continue;
        }

        s.captchaCode = solved.code;
        this.pushLog(s, `Deneme ${attempt}: kod ${solved.code} (güven ${solved.confidence.toFixed(3)}, fark ${solved.margin.toFixed(3)}, ${solved.method || 'ocr'}).`);
        this.persist(s);

        try {
          await this.submitRegistration(sessionId, { captcha: solved.code });
        } catch (err) {
          this.pushLog(s, `Kayıt gönderilemedi: ${err.message}`);
          s.error = err.message;
          s.phase = 'solving_captcha';
          s.captchaDataUrl = '';
          this.persist(s);
          await this.delay(OCR_RETRY_DELAY_MS);
          continue;
        }

        if (['waiting_email', 'verifying_email', 'creating_character', 'done'].includes(s.phase)) break;

        // CAPTCHA dışı bir nedenle reddedildiyse (hesap/e-posta çakışması) tekrar denemek anlamsız
        const rejection = String(s.error || '');
        if (NON_CAPTCHA_REJECT_RE.test(rejection) && !CAPTCHA_REJECT_RE.test(rejection)) {
          this.pushLog(s, `Otomatik çözme durduruldu: ${rejection}`);
          s.phase = 'awaiting_captcha';
          break;
        }

        // Reddedildi: submitRegistration yeni görsel + csrf/nonce üretti, döngü yeni kodla devam eder
        s.phase = 'solving_captcha';
        this.persist(s);
        await this.delay(OCR_RETRY_DELAY_MS);
      }

      if (['solving_captcha', 'submitting'].includes(s.phase)) {
        s.phase = 'awaiting_captcha';
        s.error = s.error || `OCR ${OCR_MAX_ATTEMPTS} denemede kabul edilen kod üretemedi; kodu elle girin`;
        this.pushLog(s, s.error);
      }
    } finally {
      s.autoBusy = false;
      this.persist(s);
    }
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
    if (!s.csrf || !s.nonce) {
      const fresh = await this.fetchRegisterPage(s.cookie, regProxy, s.userAgent);
      s.cookie = fresh.cookie;
      s.csrf = fresh.csrf;
      s.nonce = fresh.nonce;
    }
    const usedCsrf = s.csrf;
    const usedNonce = s.nonce;
    s.phase = 'submitting';
    s.error = '';
    this.pushLog(s, `Kayıt gönderiliyor: ${s.account} (${s.email})...`);

    const form = new URLSearchParams({
      csrf: usedCsrf,
      nonce: usedNonce,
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
        ...(s.userAgent ? { 'User-Agent': s.userAgent } : {}),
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
      this.pushLog(s, `Kayıt reddedildi: ${s.error}`);

      // "Bir e-posta adresi ile en fazla 3 hesap açılabilir." vb. e-posta limit/kullanım hatasında
      // kısa bir bekleme sonrası yeni temp.tf e-posta adresi al ve formu yenile
      const isEmailLimit = /en fazla\s*\d+\s*hesap|e-posta.*(limit|kullan|kayıtlı|sınır)|email.*(limit|used|maximum)/i.test(s.error);
      if (isEmailLimit) {
        const oldEmail = s.email;
        this.pushLog(s, `E-posta limiti doldu (${oldEmail}); 3 sn bekleyip yeni temp.tf adresi alınıyor...`);
        await new Promise((r) => setTimeout(r, 3000));
        try {
          const mailProxy = await this.resolveProxy(s.mailProxyId);
          let nextEmail = '';
          for (let attempt = 0; attempt < 3; attempt++) {
            const candidate = await this.mail.createAddress({ proxy: mailProxy, exclude: [oldEmail] });
            if (candidate && candidate.toLowerCase() !== String(oldEmail || '').toLowerCase()) {
              nextEmail = candidate;
              break;
            }
            if (attempt < 2) await new Promise((r) => setTimeout(r, 1500));
          }
          if (nextEmail) {
            s.email = nextEmail;
            this.pushLog(s, `Yeni temp.tf e-posta alındı: ${nextEmail} (yeni CAPTCHA ile tekrar gönderebilirsiniz)`);
          } else {
            this.pushLog(s, 'Yeni farklı temp.tf e-posta alınamadı; mevcut adres kaldı.');
          }
        } catch (mailErr) {
          this.pushLog(s, `Yeni e-posta alınamadı: ${mailErr.message}`);
        }
      }

      const newCsrf = extractHidden(html, 'csrf');
      const newNonce = extractHidden(html, 'nonce');
      // Yanıttan taze (farklı) nonce/csrf gelmediyse veya e-posta değiştiyse register.php'yi yeniden çekerek garanti taze token al
      if (!isEmailLimit && newCsrf && newNonce && newNonce !== usedNonce) {
        s.csrf = newCsrf;
        s.nonce = newNonce;
      } else {
        try {
          const fresh = await this.fetchRegisterPage(s.cookie, regProxy, s.userAgent);
          s.cookie = fresh.cookie;
          s.csrf = fresh.csrf;
          s.nonce = fresh.nonce;
        } catch {
          if (newCsrf) s.csrf = newCsrf;
          if (newNonce) s.nonce = newNonce;
        }
      }
      try {
        s.captchaDataUrl = await this.fetchCaptchaImage(s.cookie, regProxy, s.userAgent);
      } catch { /* yoksay */ }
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
    const verifyRes = await this.verifyEmailLink(inbox.verifyUrl, regProxy, s.userAgent);
    if (!verifyRes.ok) {
      s.phase = 'error';
      s.error = verifyRes.message || 'E-posta doğrulama onaylanamadı';
      this.pushLog(s, `E-posta doğrulama başarısız: ${s.error}`);
      this.persist(s);
      return true;
    }
    this.pushLog(s, `E-posta doğrulandı: ${verifyRes.message}`);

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

  async verifyEmailLink(verifyUrl, regProxy = null, userAgent = '') {
    // 1. Adım: verify_email.php?t=<token> -> 303 + Set-Cookie: koverify=<token> (çerezi kaybetmemek için redirect kapalı)
    const uaHdr = userAgent ? { 'User-Agent': userAgent } : {};
    const r1 = await proxyFetch(verifyUrl, { headers: uaHdr, proxy: regProxy, maxRedirects: 0 });
    let cookie = mergeCookies(r1.setCookies, '');
    let pageUrl = verifyUrl;
    let pageRes = r1;

    if ([301, 302, 303, 307, 308].includes(r1.status) && r1.headers?.location) {
      pageUrl = new URL(r1.headers.location, verifyUrl).toString();
      pageRes = await proxyFetch(pageUrl, {
        headers: cookie ? { ...uaHdr, Cookie: cookie, Referer: verifyUrl } : { ...uaHdr, Referer: verifyUrl },
        proxy: regProxy,
        maxRedirects: 0,
      });
      cookie = mergeCookies(pageRes.setCookies, cookie);
    }

    const pageHtml = pageRes.text();
    const pageErr = extractMykoError(pageHtml);
    if (pageErr) return { ok: false, message: pageErr };

    // 2. Adım: Sayfadaki onay formunu (action="verify_email.php", method="post", csrf + nonce) bul ve gönder
    const formMatch = pageHtml.match(/<form[^>]*action=["'][^"']*verify_email\.php[^"']*["'][^>]*>([\s\S]*?)<\/form>/i);
    if (formMatch) {
      const formInner = formMatch[1];
      const params = new URLSearchParams();
      const hiddenRe = /<input[^>]*type=["']hidden["'][^>]*>/gi;
      let m;
      while ((m = hiddenRe.exec(formInner)) !== null) {
        const tag = m[0];
        const nameM = tag.match(/name=["']([^"']+)["']/i);
        const valM = tag.match(/value=["']([^"']*)["']/i);
        if (nameM?.[1]) params.set(nameM[1], valM ? valM[1] : '');
      }
      const postUrl = new URL('verify_email.php', pageUrl).toString();
      let postRes = await proxyFetch(postUrl, {
        method: 'POST',
        headers: {
          'Content-Type': 'application/x-www-form-urlencoded',
          ...uaHdr,
          ...(cookie ? { Cookie: cookie } : {}),
          Referer: pageUrl,
          Origin: 'https://mykoretro.com',
        },
        body: params.toString(),
        proxy: regProxy,
        maxRedirects: 0,
      });
      cookie = mergeCookies(postRes.setCookies, cookie);
      if ([301, 302, 303, 307, 308].includes(postRes.status) && postRes.headers?.location) {
        const nextUrl = new URL(postRes.headers.location, postUrl).toString();
        postRes = await proxyFetch(nextUrl, {
          headers: cookie ? { ...uaHdr, Cookie: cookie, Referer: postUrl } : { ...uaHdr, Referer: postUrl },
          proxy: regProxy,
          maxRedirects: 0,
        });
      }
      const postHtml = postRes.text();
      const postErr = extractMykoError(postHtml);
      if (postErr) return { ok: false, message: postErr };
      if (/id=["']verify-button["']/i.test(postHtml)) {
        return { ok: false, message: 'Doğrulama onay formu gönderilemedi (onay düğmesi hâlâ görünüyor)' };
      }
      const art = postHtml.match(/<article[^>]*>([\s\S]*?)<\/article>/i);
      const summary = stripTags(art ? art[1] : postHtml).slice(0, 200);
      return { ok: true, message: summary || `HTTP ${postRes.status}` };
    }

    // Form yoksa (sunucu tek adımda onayladıysa) article metnini döndür
    const art = pageHtml.match(/<article[^>]*>([\s\S]*?)<\/article>/i);
    const summary = stripTags(art ? art[1] : pageHtml).slice(0, 200);
    return { ok: pageRes.ok, message: summary || `HTTP ${pageRes.status}` };
  }

  async beginInGameCreation(s) {
    s.phase = 'creating_character';
    this.pushLog(s, `Oyuna giriş ve ${NATION_LABELS[s.nation]} / ${JOB_META[s.job].label} karakter oluşturma başlatılıyor (${s.manager})...`);
    this.persist(s);
    try {
      let pairing = this.repo.characters().find((c) => c.gameAccountId === s.gameAccountId)
        || this.repo.characters().find((c) => c.name.toLowerCase() === s.account.toLowerCase());
      if (!pairing) {
        // manager: null ile oluştur -> aşağıdaki player.add Manager'a ekleyip DB'de manager alanını bağlar
        pairing = await this.repo.createCharacter({
          accountId: null,
          gameAccountId: s.gameAccountId,
          serverId: s.serverId,
          name: s.account,
          proxyId: s.proxyId || null,
          note: `${NATION_LABELS[s.nation]} ${JOB_META[s.job].label}`,
          manager: null,
          activeProxyId: null,
        });
      }
      // Oyuncu Manager'da yüklü değilse önce Manager'a ekle
      const live = this.access.livePlayer(s.manager, s.account);
      if (!live) {
        if (pairing.manager) {
          // DB'de zaten bağlıysa doğrudan Manager'a ekle
          const addRaw = await this.hub.sendCommand(s.manager, 'player.add', { name: s.account });
          if (!addRaw?.ok && !/zaten/i.test(addRaw?.error || '')) {
            throw new Error(addRaw?.error || "Oyuncu Manager'a eklenemedi");
          }
          if (pairing.manager !== s.manager) {
            await this.repo.updateCharacter(pairing.id, { manager: s.manager, activeProxyId: null });
          }
        } else {
          const addRes = await this.access.execute(this.localAccount, s.manager, 'player.add', {
            name: s.account,
            characterId: pairing.id,
          });
          if (!addRes?.ok) {
            throw new Error(addRes?.error || "Oyuncu Manager'a eklenemedi");
          }
        }
      }
      const res = await this.access.execute(this.localAccount, s.manager, 'player.login', {
        name: s.account,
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
        s.error = '';
        this.pushLog(s, `Karakter (${s.characterName}) oluşturuldu ve oyuna giriş yaptı!`);
        this.persist(s);
        continue;
      }

      const step = p.loginStep || '';
      const choices = p.choices || {};

      if (step === 'Failed' || (p.stage === 'Offline' && p.loginError && !s.inGameSent.has('failedLogged'))) {
        s.inGameSent.add('failedLogged');
        s.phase = 'done';
        s.error = `Oyun içi giriş/oluşturma başarısız: ${p.loginError || 'bağlantı koptu'}`;
        this.pushLog(s, s.error);
        this.persist(s);
        continue;
      }

      const logStepErr = (label, resOrErr, sentKey) => {
        const msg = resOrErr?.error || resOrErr?.message || String(resOrErr || '');
        if (!msg) return;
        s.error = `${label}: ${msg}`;
        this.pushLog(s, `${label} hatası: ${msg}`);
        if (sentKey) s.inGameSent.delete(sentKey);
        this.persist(s);
      };

      if (step === 'ServerSelect' && Array.isArray(choices.servers) && choices.servers.length > 0 && !s.inGameSent.has('server')) {
        s.inGameSent.add('server');
        const idx = choices.servers[0].index;
        this.pushLog(s, `Sunucu seçiliyor: ${choices.servers[0].server} / ${choices.servers[0].channel}`);
        this.hub.sendCommand(managerName, 'player.selectServer', { name: p.name, index: idx })
          .then((res) => { if (res && res.ok === false) logStepErr('Sunucu seçimi', res, 'server'); })
          .catch((err) => logStepErr('Sunucu seçimi', err, 'server'));
      } else if (step === 'NationSelect' && !choices.creation?.pending && !s.inGameSent.has('nation')) {
        s.inGameSent.add('nation');
        this.pushLog(s, `Irk seçiliyor: ${NATION_LABELS[s.nation]} (${s.nation})`);
        this.hub.sendCommand(managerName, 'player.selectNation', { name: p.name, nation: s.nation })
          .then((res) => { if (res && res.ok === false) logStepErr('Irk seçimi', res, 'nation'); })
          .catch((err) => logStepErr('Irk seçimi', err, 'nation'));
      } else if ((step === 'CharacterChoose' || step === 'CharacterSelect') && !choices.creation?.pending) {
        const existingChar = (choices.characters || []).find((c) => c && c.name);
        if (existingChar && !s.inGameSent.has('selectChar')) {
          s.inGameSent.add('selectChar');
          this.pushLog(s, `Karakter seçiliyor: ${existingChar.name} (slot ${existingChar.slot})`);
          this.hub.sendCommand(managerName, 'player.selectCharacter', { name: p.name, slot: existingChar.slot })
            .then((res) => { if (res && res.ok === false) logStepErr('Karakter seçimi', res, 'selectChar'); })
            .catch((err) => logStepErr('Karakter seçimi', err, 'selectChar'));
        } else if (!existingChar) {
          // Önceki createCharacter sunucu tarafından reddedildiyse (ör. ad kullanımda) yeni adla 1 kez tekrar dene
          const cRes = choices.creation?.result;
          if (s.inGameSent.has('createChar') && cRes && cRes.operation === 'create' && cRes.success === false && !s.inGameSent.has('createCharRetried')) {
            s.inGameSent.add('createCharRetried');
            s.inGameSent.delete('createChar');
            s.characterName = randomAccountName();
            this.pushLog(s, `Karakter oluşturma reddedildi (${cRes.message || cRes.status}); yeni adla tekrar deneniyor: ${s.characterName}`);
            this.persist(s);
          }
          if (!s.inGameSent.has('createChar')) {
            const actualNation = Number(choices.creation?.nation || s.nation);
            const creationChoices = choices.creation?.choices || [];
            const wantedClassId = JOB_META[s.job].classIds[actualNation] || JOB_META[s.job].classIds[s.nation];
            const row = creationChoices.find((r) => Number(r.nation) === actualNation && Number(r.classId) === wantedClassId)
              || creationChoices.find((r) => Number(r.nation) === actualNation);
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
              this.pushLog(s, `Karakter oluşturuluyor: ${payload.name} (nation=${actualNation}, race=${payload.race}, class=${payload.classId})`);
              this.hub.sendCommand(managerName, 'player.createCharacter', { name: p.name, character: payload })
                .then((res) => { if (res && res.ok === false) logStepErr('Karakter oluşturma', res, 'createChar'); })
                .catch((err) => logStepErr('Karakter oluşturma', err, 'createChar'));
            }
          }
        }
      }
    }
  }
}

module.exports = { RegistrationService, NATION_LABELS, JOB_META };
