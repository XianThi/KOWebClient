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

class TempTfClient {
  async createAddress({ proxy = null, timeoutMs = 15000 } = {}) {
    const attempts = [
      `${ACCOUNT_URL}?providers=gmail&dot=1&plus=0`,
      `${ACCOUNT_URL}?providers=gmail,outlook,hotmail&dot=1&plus=1`,
    ];
    let lastErr = '';
    for (const url of attempts) {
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
          return data.email.trim().toLowerCase();
        }
      } catch (err) {
        lastErr = err.message;
      }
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
