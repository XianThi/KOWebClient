'use strict';

// Proxy satırı ayrıştırma ve proxy üzerinden URL testi (SOCKS5 / SOCKS4(a) / HTTP CONNECT + HTTP/HTTPS isteği).

const net = require('net');
const tls = require('tls');

const { normalizeWarpConfig } = require('./warp');

const TYPES = ['socks5', 'socks4', 'http', 'warp'];
const DEFAULT_TEST_URL = 'https://www.google.com.tr';

// Desteklenen biçimler:
//   socks5://kullanici:sifre@host:port   socks4://kullanici@host:port   http://host:port
//   kullanici:sifre@host:port            host:port            host:port:kullanici:sifre
function parseProxyLine(line, defaultType = 'socks5') {
  let text = String(line || '').trim();
  if (!text || text.startsWith('#')) return null;

  let type = defaultType;
  const scheme = text.match(/^([a-z0-9]+):\/\//i);
  if (scheme) {
    type = scheme[1].toLowerCase();
    if (type === 'socks' || type === 'socks5h') type = 'socks5';
    if (type === 'socks4a') type = 'socks4';
    if (type === 'https') type = 'http';
    text = text.slice(scheme[0].length);
  }
  if (!TYPES.includes(type)) throw new Error(`Desteklenmeyen proxy tipi: ${type}`);

  let username = '';
  let password = '';
  let hostPort = text;

  const at = text.lastIndexOf('@');
  if (at >= 0) {
    const credentials = text.slice(0, at);
    hostPort = text.slice(at + 1);
    const colon = credentials.indexOf(':');
    username = colon >= 0 ? credentials.slice(0, colon) : credentials;
    password = colon >= 0 ? credentials.slice(colon + 1) : '';
  }

  const parts = hostPort.split(':');
  if (at < 0 && parts.length === 4) {
    [, , username, password] = parts;
  } else if (parts.length !== 2) {
    throw new Error(`Biçim anlaşılamadı: ${line}`);
  }

  const host = parts[0].trim();
  const port = Number(parts[1]);
  if (!host || !Number.isInteger(port) || port < 1 || port > 65535) throw new Error(`Geçersiz host/port: ${line}`);

  return { type, host, port, username, password };
}

function validateProxy(input) {
  const type = String(input.type || 'socks5').toLowerCase();
  if (!TYPES.includes(type)) throw new Error('Proxy tipi socks5, socks4, http veya warp olmalı');
  const maxUses = Math.max(0, Math.floor(Number(input.maxUses) || 0));
  if (type === 'warp') {
    const rawPort = input.port === '' || input.port === null || input.port === undefined ? 0 : Number(input.port);
    if (!Number.isInteger(rawPort) || rawPort < 0 || rawPort > 65535) throw new Error('Yerel port 0 (otomatik) veya 1-65535 arasında olmalı');
    return {
      type: 'warp',
      host: '127.0.0.1',
      port: rawPort,
      username: '',
      password: '',
      maxUses,
      warpConfig: normalizeWarpConfig(input.warpConfig),
    };
  }
  const host = String(input.host || '').trim();
  if (!host || host.length > 255) throw new Error('Host gerekli');
  const port = Number(input.port);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('Geçerli bir port girin (1-65535)');
  const username = String(input.username || '');
  const password = String(input.password || '');
  if (username.length > 255 || password.length > 255) throw new Error('Kullanıcı adı/şifre 255 karakteri aşamaz');
  return { type, host, port, username, password, maxUses, warpConfig: {} };
}

// "google.com.tr", "http://site:8080/yol" gibi girdileri { url, protocol, host, port, path } yapısına çevirir.
function parseTestUrl(input) {
  let text = String(input || '').trim() || DEFAULT_TEST_URL;
  if (!/^[a-z]+:\/\//i.test(text)) text = `https://${text}`;
  let url;
  try {
    url = new URL(text);
  } catch {
    throw new Error(`Geçersiz URL: ${input}`);
  }
  if (url.protocol !== 'http:' && url.protocol !== 'https:') throw new Error('URL http:// veya https:// olmalı');
  const https = url.protocol === 'https:';
  return {
    url: url.toString(),
    https,
    host: url.hostname.replace(/^\[|\]$/g, ''),
    port: Number(url.port) || (https ? 443 : 80),
    path: `${url.pathname || '/'}${url.search}`,
  };
}

// ------------------------------------------------------------------ Test

// Proxy üzerinden hedef URL'ye tünel açar, HTTP(S) GET gönderir ve durum kodunu okur.
function testProxy(proxy, target, timeoutMs = 10000) {
  const started = Date.now();

  return new Promise((resolve) => {
    const socket = net.connect({ host: proxy.host, port: proxy.port });
    let stream = socket;
    let buffer = Buffer.alloc(0);
    let waiter = null;
    let finished = false;

    const finish = (ok, error, status = null) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      stream.destroy();
      socket.destroy();
      resolve({ ok, error: error || null, status, ms: Date.now() - started, at: Date.now(), target: target.url });
    };
    const timer = setTimeout(() => finish(false, 'Zaman aşımı'), timeoutMs);

    // Tünel kurulana kadar ham veri okuma yardımcıları
    const onData = (data) => {
      buffer = Buffer.concat([buffer, data]);
      check();
    };
    const check = () => {
      if (!waiter) return;
      if (waiter.until) {
        const end = buffer.indexOf(waiter.until);
        if (end < 0) return;
        const chunk = buffer.subarray(0, end + waiter.until.length);
        buffer = buffer.subarray(end + waiter.until.length);
        const { res } = waiter;
        waiter = null;
        res(chunk);
      } else if (buffer.length >= waiter.n) {
        const chunk = buffer.subarray(0, waiter.n);
        buffer = buffer.subarray(waiter.n);
        const { res } = waiter;
        waiter = null;
        res(chunk);
      }
    };
    const read = (n) => new Promise((res) => { waiter = { n, res }; check(); });
    const readUntil = (until) => new Promise((res) => { waiter = { until, res }; check(); });

    socket.on('error', (err) => finish(false, err.message));
    socket.on('close', () => finish(false, 'Proxy bağlantıyı kapattı'));
    socket.on('data', onData);

    const openTunnel = async () => {
      if (proxy.type === 'http') {
        let request = `CONNECT ${target.host}:${target.port} HTTP/1.1\r\nHost: ${target.host}:${target.port}\r\n`;
        if (proxy.username) request += `Proxy-Authorization: Basic ${Buffer.from(`${proxy.username}:${proxy.password}`).toString('base64')}\r\n`;
        socket.write(`${request}\r\n`);
        const header = (await readUntil('\r\n\r\n')).toString('latin1');
        const statusLine = header.slice(0, header.indexOf('\r\n'));
        if (!/^HTTP\/\d(\.\d)? 200/.test(statusLine)) throw new Error(statusLine.includes(' 407') ? 'Proxy kimlik doğrulaması başarısız (407)' : `Proxy reddetti: ${statusLine}`);
        return;
      }

      if (proxy.type === 'socks4') {
        // SOCKS4: IPv4 hedef; değilse SOCKS4a (DSTIP 0.0.0.1 + hedef adı). Şifre yok, kullanıcı adı USERID.
        if (net.isIPv6(target.host)) throw new Error('SOCKS4 IPv6 hedefleri desteklemiyor');
        const ipv4 = net.isIPv4(target.host);
        const port = Buffer.from([target.port >> 8, target.port & 0xff]);
        const ip = ipv4 ? Buffer.from(target.host.split('.').map(Number)) : Buffer.from([0, 0, 0, 1]);
        const parts = [Buffer.from([4, 1]), port, ip, Buffer.from(proxy.username || ''), Buffer.from([0])];
        if (!ipv4) parts.push(Buffer.from(target.host), Buffer.from([0]));
        socket.write(Buffer.concat(parts));
        const reply = await read(8);
        if (reply[0] !== 0) throw new Error('SOCKS4 sunucusu değil');
        if (reply[1] !== 0x5a) {
          const reasons = { 0x5b: 'istek reddedildi', 0x5c: 'identd çalışmıyor', 0x5d: 'identd kullanıcıyı doğrulamadı' };
          throw new Error(`SOCKS4 reddetti: ${reasons[reply[1]] || `kod 0x${reply[1].toString(16)}`}`);
        }
        return;
      }

      const useAuth = !!proxy.username;
      socket.write(Buffer.from(useAuth ? [5, 2, 0, 2] : [5, 1, 0]));
      const greeting = await read(2);
      if (greeting[0] !== 5) throw new Error('SOCKS5 sunucusu değil');
      if (greeting[1] === 2 && useAuth) {
        const u = Buffer.from(proxy.username);
        const p = Buffer.from(proxy.password);
        socket.write(Buffer.concat([Buffer.from([1, u.length]), u, Buffer.from([p.length]), p]));
        const auth = await read(2);
        if (auth[1] !== 0) throw new Error('Proxy kullanıcı adı veya şifresi hatalı');
      } else if (greeting[1] !== 0) {
        throw new Error('Kimlik doğrulama yöntemi kabul edilmedi');
      }

      const host = Buffer.from(target.host);
      socket.write(Buffer.concat([Buffer.from([5, 1, 0, 3, host.length]), host, Buffer.from([target.port >> 8, target.port & 0xff])]));
      const reply = await read(5);
      if (reply[1] !== 0) throw new Error(`Hedefe bağlanılamadı (SOCKS kodu ${reply[1]})`);
      const rest = reply[3] === 1 ? 5 : reply[3] === 4 ? 17 : reply[4] + 2;
      await read(rest);
    };

    socket.on('connect', async () => {
      try {
        await openTunnel();
      } catch (err) {
        finish(false, err.message);
        return;
      }

      // Tünel hazır: HTTP isteği (HTTPS ise TLS ile)
      socket.removeListener('data', onData);
      const leftover = buffer;
      if (target.https) {
        stream = tls.connect({ socket, servername: net.isIP(target.host) ? undefined : target.host, rejectUnauthorized: false });
        stream.on('error', (err) => finish(false, `TLS hatası: ${err.message}`));
      } else if (leftover.length > 0) {
        socket.unshift(leftover);
      }

      let response = '';
      stream.on('data', (data) => {
        response += data.toString('latin1');
        const lineEnd = response.indexOf('\r\n');
        if (lineEnd < 0) return;
        const match = /^HTTP\/\d(?:\.\d)? (\d{3})/.exec(response.slice(0, lineEnd));
        if (match) finish(true, null, Number(match[1]));
        else finish(false, 'Geçersiz HTTP yanıtı');
      });

      const send = () => stream.write(`GET ${target.path} HTTP/1.1\r\nHost: ${target.host}\r\nUser-Agent: KOManager-ProxyTest\r\nAccept: */*\r\nConnection: close\r\n\r\n`);
      if (target.https) stream.once('secureConnect', send);
      else send();
    });
  });
}

function publicProxy(proxy, uses) {
  return { id: proxy.id, name: proxy.name, type: proxy.type, enabled: proxy.enabled, maxUses: proxy.maxUses, uses };
}

module.exports = { TYPES, DEFAULT_TEST_URL, parseProxyLine, validateProxy, parseTestUrl, testProxy, publicProxy };
