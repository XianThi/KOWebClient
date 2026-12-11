'use strict';

// Cloudflare WARP (usque / MASQUE) yerel SOCKS5 tünel yöneticisi.
// Sistemin genel ağ trafiğine dokunmadan (TUN/routing değiştirmeden), her WARP proxy kaydı için
// izole bir 127.0.0.1:<port> SOCKS5 tüneli çalıştırır.

const fs = require('fs');
const net = require('net');
const tls = require('tls');
const path = require('path');
const { spawn, execFile } = require('child_process');

const WARP_MODES = ['http2', 'http3', 'l4'];
const WARP_IP_MODES = ['ipv6', 'dual', 'ipv4'];
const USQUE_RELEASE_URL = 'https://github.com/Diniboy1123/usque/releases/download/v4.2.1/usque_4.2.1_windows_amd64.zip';
const DEFAULT_PORT_START = 41000;
const MAX_LOGS = 40;

function normalizeWarpConfig(raw = {}) {
  const src = raw && typeof raw === 'object' ? raw : {};
  const modeRaw = String(src.mode || 'http2').toLowerCase();
  const mode = WARP_MODES.includes(modeRaw) ? modeRaw : 'http2';
  const connectPort = Number(src.connectPort) || 443;
  const sni = String(src.sni || '').trim().slice(0, 128);
  let ipMode = String(src.ipMode || '').toLowerCase();
  if (!WARP_IP_MODES.includes(ipMode)) {
    ipMode = src.ipv4Only ? 'ipv4' : 'dual';
  }
  return {
    mode,
    ipMode,
    connectPort: connectPort >= 1 && connectPort <= 65535 ? connectPort : 443,
    sni,
  };
}

function isPortFree(port, host = '127.0.0.1') {
  return new Promise((resolve) => {
    const srv = net.createServer();
    srv.unref();
    srv.once('error', () => resolve(false));
    srv.once('listening', () => {
      srv.close(() => resolve(true));
    });
    srv.listen(port, host);
  });
}

function probeTcp(port, host = '127.0.0.1', timeoutMs = 400) {
  return new Promise((resolve) => {
    const socket = net.connect({ host, port });
    let done = false;
    const finish = (ok) => {
      if (done) return;
      done = true;
      socket.destroy();
      resolve(ok);
    };
    socket.setTimeout(timeoutMs, () => finish(false));
    socket.once('connect', () => finish(true));
    socket.once('error', () => finish(false));
  });
}

// Yerel HTTP CONNECT tüneli üzerinden Cloudflare trace okuyarak gerçek çıkış IP ve konum bilgisini alır.
function fetchWarpTrace(port, host = '127.0.0.1', timeoutMs = 8000, ipMode = 'dual') {
  const targetAuthority = ipMode === 'ipv6' ? '[2606:4700:4700::1111]:443' : '1.1.1.1:443';
  const targetHostHeader = ipMode === 'ipv6' ? '[2606:4700:4700::1111]' : '1.1.1.1';
  return new Promise((resolve) => {
    const socket = net.connect({ host, port });
    let buf = Buffer.alloc(0);
    let finished = false;

    const finish = (result) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      socket.destroy();
      resolve(result);
    };
    const timer = setTimeout(() => finish(null), timeoutMs);

    socket.on('error', () => finish(null));
    socket.on('close', () => finish(null));

    const onConnectReply = (chunk) => {
      buf = Buffer.concat([buf, chunk]);
      const headerEnd = buf.indexOf('\r\n\r\n');
      if (headerEnd < 0) return;
      socket.removeListener('data', onConnectReply);
      const header = buf.subarray(0, headerEnd).toString('latin1');
      const statusLine = header.slice(0, header.indexOf('\r\n'));
      if (!/^HTTP\/\d(\.\d)? 200/.test(statusLine)) return finish(null);

      const tlsStream = tls.connect({ socket, servername: 'cloudflare-dns.com', rejectUnauthorized: false });
      tlsStream.on('error', () => finish(null));
      let raw = '';
      tlsStream.on('data', (d) => {
        raw += d.toString('utf8');
      });
      tlsStream.on('end', () => {
        const idx = raw.indexOf('\r\n\r\n');
        if (idx < 0) return finish(null);
        const body = raw.slice(idx + 4);
        const info = {};
        for (const line of body.split(/\r?\n/)) {
          const eq = line.indexOf('=');
          if (eq > 0) info[line.slice(0, eq).trim()] = line.slice(eq + 1).trim();
        }
        if (!info.ip) return finish(null);
        finish({
          ip: info.ip,
          loc: info.loc || '',
          warp: info.warp || '',
          colo: info.colo || '',
          at: Date.now(),
        });
      });
      tlsStream.once('secureConnect', () => {
        tlsStream.write(
          'GET /cdn-cgi/trace HTTP/1.1\r\n'
          + `Host: ${targetHostHeader}\r\n`
          + 'User-Agent: KOManager-WarpCheck\r\n'
          + 'Connection: close\r\n\r\n'
        );
      });
    };

    socket.on('data', onConnectReply);
    socket.on('connect', () => {
      socket.write(`CONNECT ${targetAuthority} HTTP/1.1\r\nHost: ${targetAuthority}\r\n\r\n`);
    });
  });
}

class WarpManager {
  constructor({ rootDir, config = {}, repo }) {
    this.rootDir = rootDir;
    this.repo = repo;
    this.cacheRoot = path.resolve(rootDir, config.warp?.cacheDir || 'data/warp');
    const defaultBin = path.join(rootDir, 'tools', 'usque', process.platform === 'win32' ? 'usque.exe' : 'usque');
    this.binaryPath = config.warp?.binaryPath ? path.resolve(rootDir, config.warp.binaryPath) : defaultBin;
    this.tunnels = new Map(); // proxyId -> { child, port, state, error, exitIp, exitLoc, exitColo, warpState, startedAt, logs, startPromise }
    this.installing = null;
  }

  isInstalled() {
    try {
      return fs.statSync(this.binaryPath).isFile();
    } catch {
      return false;
    }
  }

  // Binary eksikse GitHub resmi sürümünden indirip kurar (Windows x64).
  async installBinary() {
    if (this.isInstalled()) return { ok: true, path: this.binaryPath, alreadyInstalled: true };
    if (this.installing) return this.installing;
    if (process.platform !== 'win32') {
      throw new Error(`usque binary bulunamadı: ${this.binaryPath}`);
    }

    this.installing = new Promise((resolve, reject) => {
      const dir = path.dirname(this.binaryPath);
      fs.mkdirSync(dir, { recursive: true });
      const psScript = [
        '$ErrorActionPreference = "Stop"',
        `$dir = "${dir.replace(/"/g, '""')}"`,
        '$zip = Join-Path $dir "usque.zip"',
        `Invoke-WebRequest -Uri "${USQUE_RELEASE_URL}" -OutFile $zip`,
        'Expand-Archive -Path $zip -DestinationPath $dir -Force',
        'Remove-Item $zip -Force',
      ].join('; ');
      execFile('powershell', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', psScript], { windowsHide: true, timeout: 120000 }, (err, _stdout, stderr) => {
        this.installing = null;
        if (err) return reject(new Error(`usque indirilemedi: ${stderr || err.message}`));
        if (!this.isInstalled()) return reject(new Error('usque arşivi açıldı ancak usque.exe bulunamadı'));
        resolve({ ok: true, path: this.binaryPath });
      });
    });
    return this.installing;
  }

  // Kullanılmayan bir yerel port seçer (41000+).
  async allocatePort(excludeIds = new Set()) {
    const used = new Set();
    for (const p of this.repo.proxies()) {
      if (p.type === 'warp' && !excludeIds.has(p.id) && p.port > 0) used.add(p.port);
    }
    for (const [id, t] of this.tunnels.entries()) {
      if (!excludeIds.has(id) && t.port > 0) used.add(t.port);
    }
    for (let port = DEFAULT_PORT_START; port < DEFAULT_PORT_START + 2000; port++) {
      if (used.has(port)) continue;
      if (await isPortFree(port)) return port;
    }
    throw new Error('WARP tüneli için boş yerel port bulunamadı');
  }

  statusOf(proxyId) {
    const t = this.tunnels.get(proxyId);
    if (!t) {
      return {
        state: 'stopped',
        running: false,
        port: null,
        pid: null,
        error: null,
        exitIp: null,
        exitLoc: null,
        exitColo: null,
        warpState: null,
        startedAt: null,
      };
    }
    return {
      state: t.state,
      running: t.state === 'running',
      port: t.port || null,
      pid: t.child?.pid || null,
      error: t.error || null,
      exitIp: t.exitIp || null,
      exitLoc: t.exitLoc || null,
      exitColo: t.exitColo || null,
      warpState: t.warpState || null,
      startedAt: t.startedAt || null,
    };
  }

  overview() {
    const running = [...this.tunnels.values()].filter((t) => t.state === 'running').length;
    return {
      installed: this.isInstalled(),
      binaryPath: this.binaryPath,
      runningCount: running,
      modes: WARP_MODES,
    };
  }

  async syncEnabled() {
    if (!this.isInstalled()) return;
    const warpProxies = this.repo.proxies().filter((p) => p.type === 'warp' && p.enabled);
    for (const proxy of warpProxies) {
      this.start(proxy).catch((err) => {
        console.warn(`[warp] ${proxy.name} başlatılamadı: ${err.message}`);
      });
    }
  }

  async ensureRunning(proxy) {
    if (!proxy || proxy.type !== 'warp') {
      throw new Error('WARP proxy değil');
    }
    const existing = this.tunnels.get(proxy.id);
    if (existing && existing.state === 'running' && existing.child && !existing.child.killed) {
      return existing;
    }
    if (existing?.startPromise) {
      return existing.startPromise;
    }
    return this.start(proxy);
  }

  // C++ Manager'a (hem TCP hem WinHTTP WSS köprüsü) ve testProxy'ye verilecek yerel HTTP CONNECT ucu.
  async resolveEndpoint(proxy) {
    if (!proxy) return null;
    if (proxy.type !== 'warp') {
      return {
        type: proxy.type,
        host: proxy.host,
        port: proxy.port,
        username: proxy.username || '',
        password: proxy.password || '',
      };
    }
    const t = await this.ensureRunning(proxy);
    return {
      type: 'http',
      host: '127.0.0.1',
      port: t.port,
      username: '',
      password: '',
    };
  }

  // Profil klasöründe config.json yoksa ücretsiz Cloudflare WARP MASQUE cihaz kaydı oluşturur.
  async ensureRegistered(cacheDir) {
    const configPath = path.join(cacheDir, 'config.json');
    if (fs.existsSync(configPath)) return configPath;
    fs.mkdirSync(cacheDir, { recursive: true });
    await new Promise((resolve, reject) => {
      execFile(
        this.binaryPath,
        ['register', '-a', '-c', configPath],
        { cwd: cacheDir, windowsHide: true, timeout: 25000 },
        (err, stdout, stderr) => {
          if (err) {
            const detail = String(stderr || stdout || err.message).trim().split(/\r?\n/).pop();
            return reject(new Error(`Cloudflare WARP kaydı başarısız: ${detail}`));
          }
          if (!fs.existsSync(configPath)) {
            return reject(new Error('Cloudflare WARP kaydı tamamlandı ancak config.json oluşturulamadı'));
          }
          resolve();
        }
      );
    });
    return configPath;
  }

  async start(proxy) {
    if (!this.isInstalled()) {
      throw new Error('usque.exe kurulu değil. Proxyler sayfasından "WARP Kur" ile indirebilirsiniz.');
    }

    const prev = this.tunnels.get(proxy.id);
    if (prev?.startPromise) return prev.startPromise;
    if (prev?.child) await this.stop(proxy.id);

    const cfg = normalizeWarpConfig(proxy.warpConfig);
    let port = Number(proxy.port) || 0;
    if (!port || !(await isPortFree(port))) {
      port = await this.allocatePort(new Set([proxy.id]));
    }

    const cacheDir = path.join(this.cacheRoot, proxy.id);
    const entry = {
      child: null,
      port,
      state: 'starting',
      error: null,
      exitIp: null,
      exitLoc: null,
      exitColo: null,
      warpState: null,
      startedAt: Date.now(),
      logs: [],
      startPromise: null,
    };
    this.tunnels.set(proxy.id, entry);

    const pushLog = (chunk) => {
      for (const line of String(chunk || '').split(/\r?\n/)) {
        const text = line.trim();
        if (!text) continue;
        entry.logs.push(text);
        if (entry.logs.length > MAX_LOGS) entry.logs.shift();
      }
    };

    const startPromise = (async () => {
      let configPath;
      try {
        configPath = await this.ensureRegistered(cacheDir);
      } catch (err) {
        entry.state = 'error';
        entry.error = err.message;
        entry.startPromise = null;
        throw err;
      }

      const subcmd = cfg.mode === 'l4' ? 'l4-http-proxy' : 'http-proxy';
      const args = [subcmd, '-c', configPath, '-b', '127.0.0.1', '-p', String(port)];
      if (subcmd === 'http-proxy') {
        args.push('--always-reconnect');
        if (cfg.mode === 'http2') args.push('--http2');
        if (cfg.ipMode === 'ipv6') {
          args.push('-F', '-d', '2606:4700:4700::1111');
        } else if (cfg.ipMode === 'ipv4') {
          args.push('-S', '-l', '--system-dns');
        } else {
          args.push('-l', '--system-dns');
        }
        if (cfg.sni) args.push('-s', cfg.sni);
      } else {
        args.push('-l', '--system-dns');
      }
      if (cfg.connectPort && cfg.connectPort !== 443) {
        args.push('-P', String(cfg.connectPort));
      }

      return new Promise((resolve, reject) => {
        let settled = false;
        let sawConnected = false;
        let sawListening = false;
        const done = (err) => {
          if (settled) return;
          settled = true;
          clearInterval(pollTimer);
          clearTimeout(timeoutTimer);
          entry.startPromise = null;
          if (err) {
            entry.state = 'error';
            entry.error = err.message;
            reject(err);
          } else {
            entry.state = 'running';
            entry.error = null;
            fetchWarpTrace(port, '127.0.0.1', 8000, cfg.ipMode).then((trace) => {
              if (trace && this.tunnels.get(proxy.id) === entry) {
                entry.exitIp = trace.ip;
                entry.exitLoc = trace.loc;
                entry.exitColo = trace.colo;
                entry.warpState = trace.warp;
              }
            }).catch(() => {});
            resolve(entry);
          }
        };

        const child = spawn(this.binaryPath, args, {
          cwd: cacheDir,
          windowsHide: true,
          stdio: ['ignore', 'pipe', 'pipe'],
        });
        entry.child = child;

        const onOutput = (data) => {
          pushLog(data);
          const text = String(data).toLowerCase();
          if (text.includes('connected to masque server')) sawConnected = true;
          if (text.includes('proxy listening')) sawListening = true;
        };
        child.stdout?.on('data', onOutput);
        child.stderr?.on('data', onOutput);

        child.on('error', (err) => {
          done(new Error(`usque başlatılamadı: ${err.message}`));
        });

        child.on('exit', (code, signal) => {
          const lastLog = entry.logs[entry.logs.length - 1] || '';
          if (!settled) {
            done(new Error(`WARP tüneli erken kapandı (kod ${code ?? signal})${lastLog ? `: ${lastLog}` : ''}`));
            return;
          }
          if (this.tunnels.get(proxy.id) === entry) {
            entry.child = null;
            if (entry.state !== 'stopped') {
              entry.state = 'error';
              entry.error = `Tünel kapandı (kod ${code ?? signal})${lastLog ? `: ${lastLog}` : ''}`;
            }
          }
        });

        const pollTimer = setInterval(async () => {
          if (settled || !entry.child) return;
          const ready = subcmd === 'http-proxy' ? sawConnected : sawListening;
          if (!ready) return;
          if (await probeTcp(port)) {
            done(null);
          }
        }, 200);
        pollTimer.unref();

        const maxWaitMs = 20000;
        const timeoutTimer = setTimeout(() => {
          const lastLog = entry.logs[entry.logs.length - 1] || '';
          try { child.kill(); } catch { /* yoksay */ }
          done(new Error(`WARP tüneli bağlanamadı (${Math.round(maxWaitMs / 1000)} sn)${lastLog ? `: ${lastLog}` : ''}`));
        }, maxWaitMs);
        timeoutTimer.unref();
      });
    })();

    entry.startPromise = startPromise;
    return startPromise;
  }

  async stop(proxyId) {
    const entry = this.tunnels.get(proxyId);
    if (!entry) return;
    entry.state = 'stopped';
    const child = entry.child;
    entry.child = null;
    this.tunnels.delete(proxyId);
    if (!child || child.exitCode !== null) return;

    await new Promise((resolve) => {
      const timer = setTimeout(() => {
        try { child.kill('SIGKILL'); } catch { /* yoksay */ }
        resolve();
      }, 2500);
      timer.unref();
      child.once('exit', () => {
        clearTimeout(timer);
        resolve();
      });
      try { child.kill(); } catch { resolve(); }
    });
  }

  async rotate(proxy, { resetIdentity = false } = {}) {
    await this.stop(proxy.id);
    if (resetIdentity) {
      const cacheDir = path.join(this.cacheRoot, proxy.id);
      try { fs.rmSync(cacheDir, { recursive: true, force: true }); } catch { /* yoksay */ }
    }
    const entry = await this.start(proxy);
    const cfg = normalizeWarpConfig(proxy.warpConfig);
    const trace = await fetchWarpTrace(entry.port, '127.0.0.1', 8000, cfg.ipMode);
    if (trace && this.tunnels.get(proxy.id) === entry) {
      entry.exitIp = trace.ip;
      entry.exitLoc = trace.loc;
      entry.exitColo = trace.colo;
      entry.warpState = trace.warp;
    }
    return entry;
  }

  async remove(proxyId) {
    await this.stop(proxyId);
    const cacheDir = path.join(this.cacheRoot, proxyId);
    try { fs.rmSync(cacheDir, { recursive: true, force: true }); } catch { /* yoksay */ }
  }

  close() {
    for (const [id, entry] of this.tunnels.entries()) {
      entry.state = 'stopped';
      if (entry.child && entry.child.exitCode === null) {
        try { entry.child.kill(); } catch { /* yoksay */ }
      }
      this.tunnels.delete(id);
    }
  }
}

module.exports = {
  WarpManager,
  WARP_MODES,
  normalizeWarpConfig,
  fetchWarpTrace,
};
