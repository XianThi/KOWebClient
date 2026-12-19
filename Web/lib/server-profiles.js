'use strict';

// Oyun sunucusu protokol profilleri (adapter ayarları).
// Her sunucu kaydının `config` JSON alanı bu şemaya göre doğrulanır ve Manager'a aktarılır.

const net = require('net');

const HEX_8B_RE = /^[0-9a-fA-F]{16}$/;

const PROTOCOL_PROFILES = {
  usko_modern: {
    id: 'usko_modern',
    label: 'USKO Modern (AES-CBC + X3)',
    description: 'Güncel USKO / 2xxx tabanlı sunucular: F2/2B AES-CBC şifreleme, PW-TOKEN, 4 karakter slotu, X3/Captcha/OTP desteği.',
    defaults: {
      protocol: 'usko_modern',
      clientVersion: 0,
      gameHostMode: 'from_lobby', // 'from_lobby' | 'fixed'
      transport: {
        mode: 'tcp',              // 'tcp' | 'ws_resume_v1' | 'ws_raw'
        wsBaseUrl: '',            // Örn: wss://play.mykoretro.com/tcp
        wsOrigin: '',             // Boşsa wsBaseUrl kökeninden otomatik üretilir
      },
      crypto: {
        lobby: 'aes_f2',          // 'none' | 'aes_f2'
        game: 'aes_2b',           // 'none' | 'aes_2b' | 'jvcryption'
        privateKeyHex: '',
        publicKeyHex: '',
        compressHeader: 12,       // 8 | 12
      },
      auth: {
        passwordMode: 'pw_token', // 'pw_token' | 'plain'
        autoKickOnline: false,
      },
      modules: {
        x3: { enabled: true, source: 'pool', host: '', port: 49000, version: 1 },
        captcha: { enabled: true, source: 'pool', host: '', port: 3000 },
        otp: { enabled: true },
      },
    },
    defaultPorts: { loginPort: 0, gamePort: 15001 },
  },
  ko_1298: {
    id: 'ko_1298',
    label: 'KO 1298 / 1299 Klasik (JvCryption)',
    description: '1298/1299 MYKO ve klasik PVP sunucuları: şifresiz lobi (F5/F3), düz metin şifre, 2B JvCryption, 3 karakter slotu, X3/Captcha/OTP kapalı.',
    defaults: {
      protocol: 'ko_1298',
      clientVersion: 1299,
      gameHostMode: 'from_lobby',
      transport: {
        mode: 'tcp',
        wsBaseUrl: '',
        wsOrigin: '',
        spoofForwardedFor: true,
      },
      crypto: {
        lobby: 'none',
        game: 'jvcryption',
        // Klasik 1298/1299 JvCryption private key: 0x1234567890123456 (little-endian 8 bayt)
        privateKeyHex: '5634129078563412',
        publicKeyHex: '',
        compressHeader: 8,
      },
      auth: {
        passwordMode: 'plain',
        autoKickOnline: true,
      },
      modules: {
        x3: { enabled: false, source: 'pool', host: '', port: 49000, version: 1 },
        captcha: { enabled: false, source: 'pool', host: '', port: 3000 },
        otp: { enabled: false },
      },
    },
    defaultPorts: { loginPort: 15100, gamePort: 15001 },
  },
};

function clone(obj) {
  return JSON.parse(JSON.stringify(obj));
}

function presetFor(protocol) {
  return PROTOCOL_PROFILES[protocol] || PROTOCOL_PROFILES.usko_modern;
}

function cleanHex8(value, label, required = false) {
  const cleaned = String(value ?? '').replace(/[\s:-]/g, '').toLowerCase();
  if (!cleaned) {
    if (required) throw new Error(`${label} gerekli (16 hex karakter / 8 bayt)`);
    return '';
  }
  if (!HEX_8B_RE.test(cleaned)) {
    throw new Error(`${label} tam 16 hex karakter (8 bayt) olmalı (ör. 5634129078563412)`);
  }
  return cleaned;
}

function cleanPort(value, fallback, label) {
  if (value === undefined || value === null || value === '') return fallback;
  const n = Number(value);
  if (!Number.isInteger(n) || n < 1 || n > 65535) throw new Error(`${label} 1-65535 arasında olmalı`);
  return n;
}

function cleanHostOrEmpty(value, label, requireIp = false) {
  const host = String(value ?? '').trim();
  if (!host) return '';
  if (host.length > 255 || /\s/.test(host)) throw new Error(`${label} geçersiz`);
  if (requireIp && !net.isIP(host)) throw new Error(`${label} geçerli bir IP adresi olmalı`);
  return host;
}

// Eksik veya eski sunucu kayıtlarını güvenli varsayılanlarla normalleştirir (hata fırlatmadan okumak için strict=false).
function normalizeServerConfig(raw, { strict = false } = {}) {
  const input = raw && typeof raw === 'object' ? raw : {};
  const protocolId = PROTOCOL_PROFILES[input.protocol] ? input.protocol : 'usko_modern';
  const base = clone(presetFor(protocolId).defaults);

  if (strict && input.protocol !== undefined && !PROTOCOL_PROFILES[input.protocol]) {
    throw new Error(`Desteklenmeyen protokol profili: ${input.protocol}`);
  }

  const out = base;
  out.protocol = protocolId;

  if (input.clientVersion !== undefined && input.clientVersion !== null && input.clientVersion !== '') {
    const v = Number(input.clientVersion);
    if (Number.isInteger(v) && v >= 0 && v <= 65535) out.clientVersion = v;
    else if (strict) throw new Error('İstemci sürümü 0-65535 arasında tam sayı olmalı');
  }

  if (input.gameHostMode !== undefined) {
    if (input.gameHostMode === 'from_lobby' || input.gameHostMode === 'fixed') out.gameHostMode = input.gameHostMode;
    else if (strict) throw new Error("gameHostMode 'from_lobby' veya 'fixed' olmalı");
  }

  const trIn = input.transport && typeof input.transport === 'object' ? input.transport : {};
  if (trIn.mode !== undefined) {
    if (['tcp', 'ws_resume_v1', 'ws_raw'].includes(trIn.mode)) out.transport.mode = trIn.mode;
    else if (strict) throw new Error("Taşıma kipi 'tcp', 'ws_resume_v1' veya 'ws_raw' olmalı");
  }
  if (trIn.wsBaseUrl !== undefined) {
    const rawUrl = String(trIn.wsBaseUrl ?? '').trim().replace(/\/+$/, '');
    if (rawUrl) {
      let parsed;
      try { parsed = new URL(rawUrl); } catch { parsed = null; }
      if (!parsed || (parsed.protocol !== 'ws:' && parsed.protocol !== 'wss:')) {
        if (strict) throw new Error('WebSocket taban adresi ws:// veya wss:// ile başlamalı (ör. wss://play.mykoretro.com/tcp)');
      } else {
        out.transport.wsBaseUrl = rawUrl;
      }
    } else {
      out.transport.wsBaseUrl = '';
    }
  }
  if (trIn.wsOrigin !== undefined) {
    const rawOrigin = String(trIn.wsOrigin ?? '').trim().replace(/\/+$/, '');
    if (rawOrigin) {
      let parsed;
      try { parsed = new URL(rawOrigin); } catch { parsed = null; }
      if (!parsed || (parsed.protocol !== 'http:' && parsed.protocol !== 'https:')) {
        if (strict) throw new Error('Origin http:// veya https:// ile başlamalı');
      } else {
        out.transport.wsOrigin = parsed.origin;
      }
    } else {
      out.transport.wsOrigin = '';
    }
  }
  if (strict && out.transport.mode !== 'tcp' && !out.transport.wsBaseUrl) {
    throw new Error('WebSocket taşıma seçiliyken WS/WSS taban adresi gerekli (ör. wss://play.mykoretro.com/tcp)');
  }

  const cryptoIn = input.crypto && typeof input.crypto === 'object' ? input.crypto : {};
  if (cryptoIn.lobby !== undefined) {
    if (['none', 'aes_f2'].includes(cryptoIn.lobby)) out.crypto.lobby = cryptoIn.lobby;
    else if (strict) throw new Error("Lobi kriptosu 'none' veya 'aes_f2' olmalı");
  }
  if (cryptoIn.game !== undefined) {
    if (['none', 'aes_2b', 'jvcryption'].includes(cryptoIn.game)) out.crypto.game = cryptoIn.game;
    else if (strict) throw new Error("Oyun kriptosu 'none', 'aes_2b' veya 'jvcryption' olmalı");
  }
  if (cryptoIn.privateKeyHex !== undefined) {
    if (strict) out.crypto.privateKeyHex = cleanHex8(cryptoIn.privateKeyHex, 'JvCryption Private Key', false);
    else out.crypto.privateKeyHex = HEX_8B_RE.test(String(cryptoIn.privateKeyHex || '').replace(/[\s:-]/g, ''))
      ? String(cryptoIn.privateKeyHex).replace(/[\s:-]/g, '').toLowerCase()
      : out.crypto.privateKeyHex;
  }
  if (cryptoIn.publicKeyHex !== undefined) {
    if (strict) out.crypto.publicKeyHex = cleanHex8(cryptoIn.publicKeyHex, 'JvCryption Public Key', false);
    else out.crypto.publicKeyHex = HEX_8B_RE.test(String(cryptoIn.publicKeyHex || '').replace(/[\s:-]/g, ''))
      ? String(cryptoIn.publicKeyHex).replace(/[\s:-]/g, '').toLowerCase()
      : '';
  }
  if (strict && out.crypto.game === 'jvcryption' && !out.crypto.privateKeyHex) {
    // Varsayılan klasik key yerine kullanıcı boş bıraktıysa uyar
    throw new Error('JvCryption için Private Key (16 hex karakter / 8 bayt) gerekli');
  }
  if (cryptoIn.compressHeader !== undefined) {
    const ch = Number(cryptoIn.compressHeader);
    if (ch === 8 || ch === 12) out.crypto.compressHeader = ch;
    else if (strict) throw new Error('Sıkıştırma başlık boyutu 8 veya 12 olmalı');
  }

  const authIn = input.auth && typeof input.auth === 'object' ? input.auth : {};
  if (authIn.passwordMode !== undefined) {
    if (['plain', 'pw_token'].includes(authIn.passwordMode)) out.auth.passwordMode = authIn.passwordMode;
    else if (strict) throw new Error("Şifre biçimi 'plain' veya 'pw_token' olmalı");
  }
  if (authIn.autoKickOnline !== undefined) out.auth.autoKickOnline = !!authIn.autoKickOnline;

  const modIn = input.modules && typeof input.modules === 'object' ? input.modules : {};

  // X3 modülü
  const x3In = modIn.x3 && typeof modIn.x3 === 'object' ? modIn.x3 : {};
  if (x3In.enabled !== undefined) out.modules.x3.enabled = !!x3In.enabled;
  if (x3In.source !== undefined) {
    if (['pool', 'custom'].includes(x3In.source)) out.modules.x3.source = x3In.source;
    else if (strict) throw new Error("X3 kaynağı 'pool' veya 'custom' olmalı");
  }
  if (x3In.host !== undefined) {
    out.modules.x3.host = strict
      ? cleanHostOrEmpty(x3In.host, 'X3 IP', out.modules.x3.enabled && out.modules.x3.source === 'custom')
      : String(x3In.host || '').trim();
  }
  if (x3In.port !== undefined) {
    out.modules.x3.port = strict ? cleanPort(x3In.port, 49000, 'X3 port') : (Number(x3In.port) || 49000);
  }
  if (x3In.version !== undefined && x3In.version !== '') {
    const v = Number(x3In.version);
    if (Number.isInteger(v) && v >= 1 && v <= 999) out.modules.x3.version = v;
    else if (strict) throw new Error('X3 sürümü geçerli bir tam sayı olmalı');
  }
  if (strict && out.modules.x3.enabled && out.modules.x3.source === 'custom' && !out.modules.x3.host) {
    throw new Error('Özel X3 seçiliyken X3 IP adresi gerekli');
  }

  // Captcha modülü
  const capIn = modIn.captcha && typeof modIn.captcha === 'object' ? modIn.captcha : {};
  if (capIn.enabled !== undefined) out.modules.captcha.enabled = !!capIn.enabled;
  if (capIn.source !== undefined) {
    if (['pool', 'custom'].includes(capIn.source)) out.modules.captcha.source = capIn.source;
    else if (strict) throw new Error("Captcha kaynağı 'pool' veya 'custom' olmalı");
  }
  if (capIn.host !== undefined) {
    out.modules.captcha.host = strict ? cleanHostOrEmpty(capIn.host, 'Captcha host', false) : String(capIn.host || '').trim();
  }
  if (capIn.port !== undefined) {
    out.modules.captcha.port = strict ? cleanPort(capIn.port, 3000, 'Captcha port') : (Number(capIn.port) || 3000);
  }
  if (strict && out.modules.captcha.enabled && out.modules.captcha.source === 'custom' && !out.modules.captcha.host) {
    throw new Error('Özel Captcha seçiliyken Captcha adresi gerekli');
  }

  // OTP modülü
  const otpIn = modIn.otp && typeof modIn.otp === 'object' ? modIn.otp : {};
  if (otpIn.enabled !== undefined) out.modules.otp.enabled = !!otpIn.enabled;

  return out;
}

// Manager'a gönderilecek ortak protokol/kripto/modül argümanlarını oluşturur.
function buildManagerProtocolArgs(server, { pickServiceServer } = {}) {
  const cfg = normalizeServerConfig(server?.config);
  const args = {
    loginHost: server.loginHost,
    loginPort: server.loginPort,
    gameHost: server.gameHost || '',
    gamePort: server.gamePort,
    protocol: cfg.protocol,
    clientVersion: cfg.clientVersion,
    gameHostMode: cfg.gameHostMode,
    transport: { ...cfg.transport },
    crypto: { ...cfg.crypto },
    auth: { ...cfg.auth },
    x3Enabled: !!cfg.modules.x3.enabled,
    captchaEnabled: !!cfg.modules.captcha.enabled,
    otpEnabled: !!cfg.modules.otp.enabled,
  };

  let resolvedX3 = null;
  if (cfg.modules.x3.enabled) {
    if (cfg.modules.x3.source === 'custom') {
      resolvedX3 = { host: cfg.modules.x3.host, port: cfg.modules.x3.port, version: cfg.modules.x3.version };
    } else if (pickServiceServer) {
      const picked = pickServiceServer('x3');
      if (picked) resolvedX3 = { host: picked.host, port: picked.port, version: cfg.modules.x3.version };
    }
    if (!resolvedX3) {
      throw new Error('Bu sunucu için X3 aktif ancak kullanılabilir X3 sunucusu yok; Sunucular sayfasından X3 ekleyin veya özel IP girin');
    }
    args.x3Host = resolvedX3.host;
    args.x3Port = resolvedX3.port;
    args.x3Version = resolvedX3.version || 1;
  }

  let resolvedCaptcha = null;
  if (cfg.modules.captcha.enabled) {
    if (cfg.modules.captcha.source === 'custom') {
      resolvedCaptcha = { host: cfg.modules.captcha.host, port: cfg.modules.captcha.port };
    } else if (pickServiceServer) {
      const picked = pickServiceServer('captcha');
      if (picked) resolvedCaptcha = { host: picked.host, port: picked.port };
    }
    if (resolvedCaptcha) {
      args.captchaHost = resolvedCaptcha.host;
      args.captchaPort = resolvedCaptcha.port;
    }
  }

  return { args, config: cfg, x3: resolvedX3, captcha: resolvedCaptcha };
}

function listProtocolProfiles() {
  return Object.values(PROTOCOL_PROFILES).map((p) => ({
    id: p.id,
    label: p.label,
    description: p.description,
    defaults: clone(p.defaults),
    defaultPorts: { ...p.defaultPorts },
  }));
}

module.exports = {
  PROTOCOL_PROFILES,
  normalizeServerConfig,
  buildManagerProtocolArgs,
  listProtocolProfiles,
};
