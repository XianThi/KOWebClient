'use strict';

// Yerel CAPTCHA OCR istemcisi — CaptchaResolver servisi (varsayılan 127.0.0.1:3000)
// - POST /api/recognize : multipart (alan adı: image) → 120x34 şablon / 256x64 ONNX
// - GET  /api/health    : { ready: true }
// Servis yereldir; proxy katmanı (proxy-fetch) kullanılmaz, global fetch yeterlidir.

const CAPTCHA_CHARSET = 'F7RCEPS6DNZJWGVK4H3B0UAM8YXT52Q';
const CODE_LENGTH = 5;
const CODE_RE = new RegExp(`^[${CAPTCHA_CHARSET}]{${CODE_LENGTH}}$`);
const DEFAULT_URL = 'http://127.0.0.1:3000';
const HEALTH_TTL_MS = 30_000;

let healthCache = { at: 0, ok: false, url: '' };

function normalizeUrl(value) {
  return String(value || '').trim().replace(/\/+$/, '');
}

function resolveUrl(explicit) {
  if (explicit) return normalizeUrl(explicit);
  if (process.env.CAPTCHA_OCR_URL) return normalizeUrl(process.env.CAPTCHA_OCR_URL);
  return DEFAULT_URL;
}

function normalizeCode(raw) {
  return String(raw || '').trim().toUpperCase().replace(/[^A-Z0-9]/g, '');
}

// data:image/png;base64,.... → Buffer
function decodeDataUrl(dataUrl) {
  const text = String(dataUrl || '');
  const comma = text.indexOf(',');
  if (!text.startsWith('data:') || comma < 0) throw new Error('CAPTCHA görseli data URL biçiminde değil');
  return Buffer.from(text.slice(comma + 1), 'base64');
}

async function health({ url, timeoutMs = 1500, force = false } = {}) {
  const target = resolveUrl(url);
  if (!force && healthCache.url === target && Date.now() - healthCache.at < HEALTH_TTL_MS) {
    return healthCache.ok;
  }
  let ok = false;
  try {
    const res = await fetch(`${target}/api/health`, { signal: AbortSignal.timeout(timeoutMs) });
    if (res.ok) {
      const body = await res.json().catch(() => null);
      ok = !!body && body.ready === true;
    }
  } catch {
    ok = false;
  }
  healthCache = { at: Date.now(), ok, url: target };
  return ok;
}

async function recognize(buffer, { url, timeoutMs = 8000 } = {}) {
  if (!Buffer.isBuffer(buffer) || !buffer.length) throw new Error('OCR için boş görsel gönderilemez');
  const target = resolveUrl(url);

  const form = new FormData();
  form.append('image', new Blob([buffer], { type: 'image/png' }), 'captcha.png');

  let res;
  try {
    res = await fetch(`${target}/api/recognize`, {
      method: 'POST',
      body: form,
      signal: AbortSignal.timeout(timeoutMs),
    });
  } catch (err) {
    const reason = err?.name === 'TimeoutError'
      ? `OCR servisi ${timeoutMs} ms içinde yanıt vermedi`
      : `OCR servisine ulaşılamadı (${target})`;
    throw new Error(reason);
  }

  const payload = await res.json().catch(() => null);
  if (!res.ok) {
    const detail = payload?.error || payload?.message || `HTTP ${res.status}`;
    throw new Error(`OCR servisi hata döndü: ${detail}`);
  }
  if (!payload || typeof payload.code !== 'string') throw new Error('OCR servisi geçersiz yanıt döndü');

  return {
    code: normalizeCode(payload.code),
    confidence: Number(payload.confidence ?? 0),
    minCharacterConfidence: Number(payload.minCharacterConfidence ?? payload.confidence ?? 0),
    minMargin: Array.isArray(payload.characters) && payload.characters.length
      ? payload.characters.reduce((min, c) => Math.min(min, Number(c.margin ?? 0)), Number.POSITIVE_INFINITY)
      : Number(payload.minCharacterConfidence ?? payload.confidence ?? 0),
    characters: Array.isArray(payload.characters) ? payload.characters : [],
    method: payload.method || '',
    processingMs: Number(payload.processingMs ?? 0),
    url: target,
  };
}

// Panel tarafında tek çağrı: data URL → kod + güven değerlendirmesi
async function solveDataUrl(dataUrl, options = {}) {
  const buffer = decodeDataUrl(dataUrl);
  return recognize(buffer, options);
}

module.exports = {
  CAPTCHA_CHARSET,
  CODE_LENGTH,
  CODE_RE,
  DEFAULT_URL,
  resolveUrl,
  normalizeCode,
  decodeDataUrl,
  health,
  recognize,
  solveDataUrl,
};
