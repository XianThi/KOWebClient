'use strict';

// Modüler Proxy HTTP İstemcisi (Direct / HTTP CONNECT / WARP / SOCKS5 / SOCKS4a)
// - Node.js yerleşik http/https parser'ını (chunked, gzip/deflate, headers, set-cookie) özel tünel soketi üzerinden kullanır.

const http = require('http');
const https = require('https');
const net = require('net');
const tls = require('tls');
const zlib = require('zlib');

const USER_AGENTS = [
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/132.0.0.0 Safari/537.36',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/133.0.0.0 Safari/537.36',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/134.0.0.0 Safari/537.36',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/132.0.0.0 Safari/537.36 Edg/132.0.0.0',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:133.0) Gecko/20100101 Firefox/133.0',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:134.0) Gecko/20100101 Firefox/134.0',
  'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/132.0.0.0 Safari/537.36',
];
const DEFAULT_UA = USER_AGENTS[0];
function randomUserAgent() {
  return USER_AGENTS[Math.floor(Math.random() * USER_AGENTS.length)];
}

function openProxyTunnel(proxy, targetHost, targetPort, timeoutMs = 15000) {
  return new Promise((resolve, reject) => {
    const socket = net.connect({ host: proxy.host, port: Number(proxy.port) });
    let buffer = Buffer.alloc(0);
    let waiter = null;
    let settled = false;

    const fail = (err) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      socket.destroy();
      reject(err instanceof Error ? err : new Error(String(err)));
    };
    const timer = setTimeout(() => fail(new Error('Proxy tünel zaman aşımı')), timeoutMs);

    const check = () => {
      if (!waiter) return;
      if (waiter.until) {
        const idx = buffer.indexOf(waiter.until);
        if (idx < 0) return;
        const out = buffer.subarray(0, idx + waiter.until.length);
        buffer = buffer.subarray(idx + waiter.until.length);
        const res = waiter.res;
        waiter = null;
        res(out);
      } else if (buffer.length >= waiter.n) {
        const out = buffer.subarray(0, waiter.n);
        buffer = buffer.subarray(waiter.n);
        const res = waiter.res;
        waiter = null;
        res(out);
      }
    };
    const onData = (chunk) => {
      buffer = Buffer.concat([buffer, chunk]);
      check();
    };
    const read = (n) => new Promise((res) => { waiter = { n, res }; check(); });
    const readUntil = (until) => new Promise((res) => { waiter = { until, res }; check(); });

    socket.on('error', fail);
    socket.on('close', () => fail(new Error('Proxy bağlantıyı kapattı')));
    socket.on('data', onData);

    const pType = String(proxy.type || 'http').toLowerCase();

    const handshake = async () => {
      if (pType === 'http' || pType === 'warp') {
        let req = `CONNECT ${targetHost}:${targetPort} HTTP/1.1\r\nHost: ${targetHost}:${targetPort}\r\n`;
        if (proxy.username) {
          req += `Proxy-Authorization: Basic ${Buffer.from(`${proxy.username}:${proxy.password || ''}`).toString('base64')}\r\n`;
        }
        socket.write(`${req}\r\n`);
        const header = (await readUntil('\r\n\r\n')).toString('latin1');
        const statusLine = header.slice(0, header.indexOf('\r\n'));
        if (!/^HTTP\/\d(\.\d)? 200/.test(statusLine)) {
          throw new Error(statusLine.includes(' 407') ? 'Proxy kimlik doğrulaması başarısız (407)' : `Proxy reddetti: ${statusLine}`);
        }
        return;
      }

      if (pType === 'socks4') {
        if (net.isIPv6(targetHost)) throw new Error('SOCKS4 IPv6 hedefleri desteklemiyor');
        const ipv4 = net.isIPv4(targetHost);
        const portBuf = Buffer.from([(targetPort >> 8) & 0xff, targetPort & 0xff]);
        const ipBuf = ipv4 ? Buffer.from(targetHost.split('.').map(Number)) : Buffer.from([0, 0, 0, 1]);
        const parts = [Buffer.from([4, 1]), portBuf, ipBuf, Buffer.from(proxy.username || ''), Buffer.from([0])];
        if (!ipv4) parts.push(Buffer.from(targetHost), Buffer.from([0]));
        socket.write(Buffer.concat(parts));
        const reply = await read(8);
        if (reply[0] !== 0 || reply[1] !== 90) throw new Error(`SOCKS4 bağlantıyı reddetti (${reply[1]})`);
        return;
      }

      if (pType === 'socks5') {
        const hasAuth = Boolean(proxy.username);
        socket.write(Buffer.from(hasAuth ? [5, 2, 0, 2] : [5, 1, 0]));
        const greeting = await read(2);
        if (greeting[0] !== 5) throw new Error('SOCKS5 sunucusu değil');
        if (greeting[1] === 0xff) throw new Error('SOCKS5 kimlik doğrulama yöntemi uyuşmadı');
        if (greeting[1] === 2) {
          const u = Buffer.from(proxy.username || '');
          const p = Buffer.from(proxy.password || '');
          socket.write(Buffer.concat([Buffer.from([1, u.length]), u, Buffer.from([p.length]), p]));
          const authReply = await read(2);
          if (authReply[1] !== 0) throw new Error('SOCKS5 kimlik doğrulaması başarısız');
        }
        let addr;
        if (net.isIPv4(targetHost)) {
          addr = Buffer.concat([Buffer.from([1]), Buffer.from(targetHost.split('.').map(Number))]);
        } else {
          const h = Buffer.from(targetHost);
          addr = Buffer.concat([Buffer.from([3, h.length]), h]);
        }
        const portBuf = Buffer.from([(targetPort >> 8) & 0xff, targetPort & 0xff]);
        socket.write(Buffer.concat([Buffer.from([5, 1, 0]), addr, portBuf]));
        const rep = await read(4);
        if (rep[0] !== 5 || rep[1] !== 0) throw new Error(`SOCKS5 bağlantıyı reddetti (kod=${rep[1]})`);
        if (rep[3] === 1) await read(6);
        else if (rep[3] === 4) await read(18);
        else if (rep[3] === 3) {
          const len = (await read(1))[0];
          await read(len + 2);
        }
        return;
      }

      throw new Error(`Desteklenmeyen proxy tipi: ${pType}`);
    };

    socket.once('connect', async () => {
      try {
        await handshake();
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        socket.removeListener('data', onData);
        socket.removeListener('error', fail);
        socket.removeAllListeners('close');
        if (buffer.length > 0) socket.unshift(buffer);
        resolve(socket);
      } catch (err) {
        fail(err);
      }
    });
  });
}

function decodeBody(buf, encoding) {
  const enc = String(encoding || '').toLowerCase();
  try {
    if (enc.includes('gzip')) return zlib.gunzipSync(buf);
    if (enc.includes('deflate')) return zlib.inflateSync(buf);
    if (enc.includes('br') && typeof zlib.brotliDecompressSync === 'function') return zlib.brotliDecompressSync(buf);
  } catch { /* ham döndür */ }
  return buf;
}

async function singleRequest(urlStr, { method = 'GET', headers = {}, body = null, proxy = null, timeoutMs = 15000 } = {}) {
  const url = new URL(urlStr);
  const isHttps = url.protocol === 'https:';
  const host = url.hostname.replace(/^\[|\]$/g, '');
  const port = Number(url.port) || (isHttps ? 443 : 80);

  // Proxy yoksa doğrudan Node fetch kullan
  if (!proxy) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeoutMs);
    try {
      const r = await fetch(urlStr, {
        method,
        headers: { 'User-Agent': DEFAULT_UA, ...headers },
        body: body ?? undefined,
        redirect: 'manual',
        signal: controller.signal,
      });
      const buf = Buffer.from(await r.arrayBuffer());
      const hdrs = {};
      r.headers.forEach((v, k) => { hdrs[k.toLowerCase()] = v; });
      const setCookies = typeof r.headers.getSetCookie === 'function'
        ? r.headers.getSetCookie()
        : (hdrs['set-cookie'] ? [hdrs['set-cookie']] : []);
      return {
        status: r.status,
        ok: r.status >= 200 && r.status < 300,
        headers: hdrs,
        setCookies,
        bodyBuffer: buf,
        text: () => buf.toString('utf8'),
        json: () => JSON.parse(buf.toString('utf8')),
      };
    } finally {
      clearTimeout(timer);
    }
  }

  // Proxy üzerinden tünel aç + TLS sar (https ise) + Node http/https client ile istek at
  const rawSocket = await openProxyTunnel(proxy, host, port, timeoutMs);
  const stream = isHttps
    ? tls.connect({ socket: rawSocket, servername: host, rejectUnauthorized: true })
    : rawSocket;

  const bodyBuf = body == null ? null : (Buffer.isBuffer(body) ? body : Buffer.from(String(body), 'utf8'));
  const reqHeaders = {
    Host: url.host,
    'User-Agent': DEFAULT_UA,
    'Accept-Encoding': 'gzip, deflate',
    Connection: 'close',
    ...headers,
  };
  if (bodyBuf && !Object.keys(reqHeaders).some((k) => k.toLowerCase() === 'content-length')) {
    reqHeaders['Content-Length'] = String(bodyBuf.length);
  }

  // NOT: Node.js'de https.request({ agent: false, createConnection }) createConnection'ı yoksayıp doğrudan bağlanabiliyor.
  // stream zaten proxy tüneli + (https ise) tls.connect ile sarılı olduğu için, özel http.Agent.createConnection üzerinden
  // http.request kullanmak tüm trafiğin %100 proxy tünelinden geçmesini garanti eder.
  const tunnelAgent = new http.Agent({ keepAlive: false });
  tunnelAgent.createConnection = () => stream;

  return new Promise((resolve, reject) => {
    let done = false;
    const finishErr = (err) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      stream.destroy();
      rawSocket.destroy();
      reject(err);
    };
    const timer = setTimeout(() => finishErr(new Error('HTTP isteği zaman aşımına uğradı')), timeoutMs);

    stream.on('error', finishErr);
    const req = http.request({
      hostname: host,
      port,
      path: `${url.pathname || '/'}${url.search || ''}`,
      method,
      headers: reqHeaders,
      agent: tunnelAgent,
    }, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('end', () => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        const raw = Buffer.concat(chunks);
        const buf = decodeBody(raw, res.headers['content-encoding']);
        const setCookies = Array.isArray(res.headers['set-cookie'])
          ? res.headers['set-cookie']
          : (res.headers['set-cookie'] ? [res.headers['set-cookie']] : []);
        resolve({
          status: res.statusCode || 0,
          ok: (res.statusCode || 0) >= 200 && (res.statusCode || 0) < 300,
          headers: res.headers || {},
          setCookies,
          bodyBuffer: buf,
          text: () => buf.toString('utf8'),
          json: () => JSON.parse(buf.toString('utf8')),
        });
      });
      res.on('error', finishErr);
    });
    req.on('error', finishErr);
    if (bodyBuf) req.write(bodyBuf);
    req.end();
  });
}

async function proxyFetch(urlStr, opts = {}) {
  const maxRedirects = opts.maxRedirects ?? 5;
  let currentUrl = urlStr;
  let method = opts.method || 'GET';
  let body = opts.body ?? null;
  let headers = { ...(opts.headers || {}) };

  for (let i = 0; i <= maxRedirects; i++) {
    const res = await singleRequest(currentUrl, { ...opts, method, headers, body });
    const loc = res.headers?.location;
    if (loc && [301, 302, 303, 307, 308].includes(res.status) && i < maxRedirects) {
      currentUrl = new URL(loc, currentUrl).toString();
      if (res.status === 303 || ((res.status === 301 || res.status === 302) && method === 'POST')) {
        method = 'GET';
        body = null;
        delete headers['Content-Type'];
        delete headers['content-type'];
      }
      continue;
    }
    return res;
  }
  throw new Error('Çok fazla yönlendirme (redirect)');
}

async function resolveProxyConfig(repo, warp, proxyId) {
  if (!proxyId) return null;
  const p = repo?.findProxy?.(proxyId);
  if (!p) throw new Error('Seçilen proxy bulunamadı');
  if (p.archived) throw new Error(`Seçilen proxy arşivde (başarısız): ${p.name}`);
  if (p.enabled === false) throw new Error(`Seçilen proxy pasif: ${p.name}`);
  if (p.type === 'warp') {
    if (!warp) throw new Error('WARP yöneticisi hazır değil');
    return await warp.resolveEndpoint(p);
  }
  return {
    type: p.type,
    host: p.host,
    port: Number(p.port),
    username: p.username || '',
    password: p.password || '',
  };
}

module.exports = { proxyFetch, openProxyTunnel, resolveProxyConfig, DEFAULT_UA, randomUserAgent };
