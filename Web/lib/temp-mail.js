'use strict';

// Modüler Geçici E-posta İstemcisi (temp.tf)
// - Opsiyonel proxy üzerinden geçici e-posta adresi üretir, gelen kutusunu kontrol eder ve doğrulama bağlantısını çıkarır.

const { proxyFetch } = require('./proxy-fetch');

const ACCOUNT_URL = 'https://temp.tf/api/account';
const CHECK_URL = 'https://temp.tf/api/check';

function extractVerifyLink(messages) {
  if (!Array.isArray(messages)) return null;
  for (const msg of messages) {
    const blob = [msg?.text, msg?.html, msg?.body, msg?.body_text, msg?.body_html, msg?.content, JSON.stringify(msg || {})]
      .filter(Boolean)
      .join('\n')
      .replace(/&amp;/gi, '&')
      .replace(/\\\//g, '/');
    // 1. "Düğme açılmazsa" / "kopyala" metninden sonraki tam doğrulama linki
    const afterCopy = blob.match(/(?:kopyala|açılmazsa)[^h]{0,120}(https?:\/\/(?:www\.)?mykoretro\.com\/verify_email\.php\?t=[a-zA-Z0-9_-]+)/i);
    if (afterCopy?.[1]) return afterCopy[1];
    // 2. Doğrudan verify_email.php?t=... linki
    const direct = blob.match(/https?:\/\/(?:www\.)?mykoretro\.com\/verify_email\.php\?t=[a-zA-Z0-9_-]+/i);
    if (direct?.[0]) return direct[0];
    // 3. Yedek: genel mykoretro doğrulama linki
    const urls = blob.match(/https?:\/\/(?:www\.)?mykoretro\.com\/[^\s"'<>)]+/gi) || [];
    for (const u of urls) {
      if (/verify_email|verify|confirm|activat|token/i.test(u)) return u;
    }
  }
  return null;
}

// Gmail nokta/artı takma adlarını ve diğer sağlayıcıların +tag kısmını sadeleştirerek temel adresi çıkarır
function canonicalBaseEmail(email) {
  const raw = String(email || '').trim().toLowerCase();
  const at = raw.indexOf('@');
  if (at < 1) return raw;
  let local = raw.slice(0, at);
  const domain = raw.slice(at + 1);
  const plus = local.indexOf('+');
  if (plus >= 0) local = local.slice(0, plus);
  if (domain === 'gmail.com' || domain === 'googlemail.com') local = local.replace(/\./g, '');
  return `${local}@${domain}`;
}

class TempTfClient {
  constructor() {
    this.recentBases = []; // son kullanılan temel adresler (aynı hesabın tekrar gelmesini önlemek için)
  }

  rememberBase(email) {
    const base = canonicalBaseEmail(email);
    if (!base) return;
    if (!this.recentBases.includes(base)) this.recentBases.push(base);
    if (this.recentBases.length > 100) this.recentBases.shift();
  }

  async createAddress({ proxy = null, timeoutMs = 15000, exclude = [] } = {}) {
    const excludedBases = new Set([
      ...this.recentBases,
      ...(Array.isArray(exclude) ? exclude : [exclude]).filter(Boolean).map(canonicalBaseEmail),
    ]);
    // Outlook ve Hotmail havuzu Gmail'den çok daha geniştir; sağlayıcıları rastgele karıştırarak seç
    const pool = [
      `${ACCOUNT_URL}?providers=outlook&dot=1&plus=1`,
      `${ACCOUNT_URL}?providers=hotmail&dot=1&plus=1`,
      `${ACCOUNT_URL}?providers=outlook,hotmail&dot=1&plus=1`,
      `${ACCOUNT_URL}?providers=gmail,outlook,hotmail&dot=1&plus=1`,
    ];
    for (let i = pool.length - 1; i > 0; i--) {
      const j = Math.floor(Math.random() * (i + 1));
      [pool[i], pool[j]] = [pool[j], pool[i]];
    }
    // Yedek olarak en sona klasik gmail+dot ekle
    pool.push(`${ACCOUNT_URL}?providers=gmail&dot=1&plus=0`);

    let lastErr = '';
    let fallbackEmail = '';
    for (const url of pool) {
      try {
        const res = await proxyFetch(url, {
          headers: { Referer: 'https://temp.tf/' },
          proxy,
          timeoutMs,
        });
        if (!res.ok) {
          lastErr = `HTTP ${res.status}`;
          continue;
        }
        const data = res.json();
        if (typeof data?.email === 'string' && data.email.includes('@')) {
          const email = data.email.trim().toLowerCase();
          const base = canonicalBaseEmail(email);
          if (!excludedBases.has(base)) {
            this.rememberBase(email);
            return email;
          }
          if (!fallbackEmail) fallbackEmail = email;
        }
      } catch (err) {
        lastErr = err.message;
      }
    }
    if (fallbackEmail) {
      this.rememberBase(fallbackEmail);
      return fallbackEmail;
    }
    throw new Error(`temp.tf üzerinden geçici e-posta alınamadı${lastErr ? ` (${lastErr})` : ''}`);
  }

  async checkInbox(email, { proxy = null, timeoutMs = 15000 } = {}) {
    const res = await proxyFetch(CHECK_URL, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', Referer: 'https://temp.tf/' },
      body: JSON.stringify({ email, wait: false }),
      proxy,
      timeoutMs,
    });
    if (!res.ok) {
      return { ok: false, status: res.status, messages: [], verifyUrl: null };
    }
    let payload = {};
    try { payload = res.json(); } catch { /* yoksay */ }
    const messages = Array.isArray(payload?.data) ? payload.data : [];
    return {
      ok: true,
      status: res.status,
      messages,
      verifyUrl: extractVerifyLink(messages),
    };
  }
}

module.exports = { TempTfClient, extractVerifyLink };
