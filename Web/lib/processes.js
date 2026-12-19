'use strict';

// Manager süreç yönetimi (Web sunucusunun çalıştığı Windows makinesinde).
//  - Kaynak Manager.exe'nin her sürümü SHA-256 ile tanınır ve managers/builds altına sabit isimle kopyalanır;
//    böylece yeni derleme çalışan süreçleri etkilemez, "Güncelle" ile süreç yeni sürüme geçirilir.
//  - Süreçler --service modunda çalışır; ayarlar diske yazılmaz, KO_MANAGER_CONFIG ortam değişkeniyle bellekten verilir.
//    Sonrasındaki tüm iletişim (komut, durum, log) WebSocket üzerindendir; Manager diske okuma/yazma yapmaz.
//  - Süreçler bağımsız (detached) başlatılır; Web yeniden başlasa da çalışmaya devam eder ve PID ile yeniden sahiplenilir.
//  - CPU/RAM bilgileri Manager'ın kendi durum mesajından (status.process) gelir.

const fs = require('fs');
const os = require('os');
const path = require('path');
const crypto = require('crypto');
const { spawn, execFile } = require('child_process');

const STOP_TIMEOUT_MS = 6000;
const MONITOR_INTERVAL_MS = 3000;

class ProcessError extends Error {}

function sha256File(file) {
  return new Promise((resolve, reject) => {
    const hash = crypto.createHash('sha256');
    fs.createReadStream(file).on('data', (d) => hash.update(d)).on('end', () => resolve(hash.digest('hex'))).on('error', reject);
  });
}

function isAlive(pid) {
  if (!pid) return false;
  try {
    process.kill(pid, 0);
    return true;
  } catch (err) {
    return err.code === 'EPERM';
  }
}

// PID'nin hâlâ bizim EXE'miz olup olmadığını kontrol eder (PID yeniden kullanımına karşı).
function processImageName(pid) {
  return new Promise((resolve) => {
    if (process.platform !== 'win32') return resolve(null);
    execFile('tasklist', ['/FI', `PID eq ${pid}`, '/FO', 'CSV', '/NH'], { windowsHide: true }, (err, stdout) => {
      if (err) return resolve(null);
      const match = /^"([^"]+)"/.exec(String(stdout).trim());
      resolve(match ? match[1] : null);
    });
  });
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function pipeLines(stream, onLine) {
  if (!stream) return;
  stream.setEncoding('utf8');
  let buffer = '';
  stream.on('data', (chunk) => {
    buffer += chunk;
    const lines = buffer.split(/\r?\n/);
    buffer = lines.pop() ?? '';
    for (const line of lines) {
      if (line.length > 0) onLine(line);
    }
  });
  stream.on('end', () => {
    if (buffer.length > 0) {
      onLine(buffer);
      buffer = '';
    }
  });
  stream.on('error', () => {});
  stream.unref();
}

class ProcessSupervisor {
  constructor({ rootDir, config, repo, hub, gameData, bakesDir }) {
    this.config = config;
    this.repo = repo;
    this.hub = hub;
    this.sourceExe = path.resolve(rootDir, config.managers.sourceExe);
    this.baseDir = path.resolve(rootDir, config.managers.dataDir);
    this.dataDb = gameData.file;
    this.bakesDir = bakesDir || ''; // mutlak yol; boşsa Manager Data.db'nin yanındaki Bakes klasörünü kullanır
    this.buildsDir = path.join(this.baseDir, 'builds');
    this.instancesDir = path.join(this.baseDir, 'instances');
    this.children = new Map(); // process id -> ChildProcess (bu Web oturumunda başlatılanlar)
    this.pipedManagers = new Set(); // stdout/stderr çıktısı bu Web oturumunda CLI'ye aktarılan Manager adları
    this.busy = new Set();     // aynı süreç üzerinde eşzamanlı işlem engeli
    this.buildCache = null;    // { mtimeMs, size, build }
    this.cpuSample = null;

    fs.mkdirSync(this.buildsDir, { recursive: true });
  }

  // ---------------------------------------------------------------- Başlangıç / izleme

  async init() {
    // Önceki Web oturumundan kalan süreçleri sahiplen (ya da kapanmış olarak işaretle).
    for (const proc of this.repo.processes()) {
      if (!proc.pid) continue;
      const build = this.repo.findBuild(proc.buildId);
      const image = isAlive(proc.pid) ? await processImageName(proc.pid) : null;
      if (image && build && image.toLowerCase() === build.fileName.toLowerCase()) {
        console.log(`[proc] Çalışan süreç sahiplenildi: ${proc.managerName} (PID ${proc.pid})`);
      } else {
        await this.markExited(proc, null);
      }
    }

    this.monitor = setInterval(() => this.checkProcesses().catch((err) => console.error('[proc]', err.message)), MONITOR_INTERVAL_MS);
    this.monitor.unref();
    await this.currentBuild().catch((err) => console.warn(`[proc] ${err.message}`));
  }

  async checkProcesses() {
    for (const proc of this.repo.processes()) {
      if (proc.pid && !this.children.has(proc.id) && !isAlive(proc.pid)) await this.markExited(proc, null);
    }
  }

  async markExited(proc, code) {
    if (!proc.pid) return;
    const runtime = proc.startedAt ? Math.max(0, Date.now() - proc.startedAt) : 0;
    await this.repo.updateProcess(proc.id, {
      pid: null,
      startedAt: null,
      totalRuntimeMs: (proc.totalRuntimeMs || 0) + runtime,
      lastExitAt: Date.now(),
      lastExitCode: code,
    });
    this.children.delete(proc.id);
    console.log(`[proc] Süreç kapandı: ${proc.managerName} (çıkış kodu ${code ?? '?'})`);
  }

  // ---------------------------------------------------------------- Sürümler

  // Kaynak EXE'nin güncel sürümü; ilk görüldüğünde builds klasörüne kopyalanır ve veritabanına kaydedilir.
  async currentBuild() {
    let stat;
    try {
      stat = fs.statSync(this.sourceExe);
    } catch {
      throw new ProcessError(`Manager EXE bulunamadı: ${this.sourceExe} (config.json > managers.sourceExe)`);
    }
    if (this.buildCache && this.buildCache.mtimeMs === stat.mtimeMs && this.buildCache.size === stat.size) {
      return this.repo.findBuild(this.buildCache.id) || this.registerBuild(stat);
    }
    return this.registerBuild(stat);
  }

  async registerBuild(stat) {
    const sha = await sha256File(this.sourceExe);
    let build = this.repo.findBuild(sha);
    if (!build) {
      const d = new Date(stat.mtimeMs);
      const stamp = `${d.getFullYear()}${String(d.getMonth() + 1).padStart(2, '0')}${String(d.getDate()).padStart(2, '0')}`;
      const fileName = `Manager_${stamp}_${sha.slice(0, 10)}.exe`;
      const target = path.join(this.buildsDir, fileName);
      if (!fs.existsSync(target)) fs.copyFileSync(this.sourceExe, target);
      build = await this.repo.createBuild({ id: sha, fileName, label: null, size: stat.size, builtAt: stat.mtimeMs });
      console.log(`[proc] Yeni Manager sürümü kaydedildi: ${fileName}`);
    }
    this.buildCache = { mtimeMs: stat.mtimeMs, size: stat.size, id: build.id };
    return build;
  }

  buildPath(build) {
    return path.join(this.buildsDir, build.fileName);
  }

  async setBuildLabel(buildId, label) {
    const build = this.repo.findBuild(buildId);
    if (!build) throw new ProcessError('Sürüm bulunamadı');
    await this.repo.updateBuild(build.id, { label: String(label || '').trim().slice(0, 128) || null });
    return build;
  }

  // ---------------------------------------------------------------- Kayıt

  // Eski sürümlerden kalan süreç klasörü (yalnızca kayıt silinirken temizlenir)
  instanceDir(proc) {
    return path.join(this.instancesDir, proc.id);
  }

  // Manager ayarları: ortam değişkeniyle aktarılır (dosya yok). pakDatabase boş: yerel SQLite açılmaz.
  managerConfig(proc) {
    return {
      managerName: proc.managerName,
      webUrl: `ws://127.0.0.1:${this.config.port}/ws/manager`,
      webKey: this.config.managerKey,
      networkThreads: 2,
      statusIntervalMs: 1000,
      reconnectDelayMs: 3000,
      connectTimeoutMs: 10000,
      logLevel: 'info',
      pakDatabase: '',
      dataDb: this.dataDb,
      bakesDir: this.bakesDir,
      maxCharacters: proc.maxCharacters,
    };
  }

  async register({ label, maxCharacters }) {
    const build = await this.currentBuild();
    let managerName;
    do managerName = `Manager-${crypto.randomBytes(3).toString('hex').toUpperCase()}`;
    while (this.repo.findProcessByManager(managerName) || this.hub.managers.has(managerName));

    const proc = await this.repo.createProcess({
      label: String(label || '').trim().slice(0, 128),
      managerName,
      buildId: build.id,
      maxCharacters: cleanMaxCharacters(maxCharacters),
      pid: null,
      startedAt: null,
      totalRuntimeMs: 0,
      runCount: 0,
      lastExitAt: null,
      lastExitCode: null,
    });
    return proc;
  }

  async update(id, { label, maxCharacters }) {
    const proc = this.require(id);
    const patch = {};
    if (label !== undefined) patch.label = String(label || '').trim().slice(0, 128);
    if (maxCharacters !== undefined) patch.maxCharacters = cleanMaxCharacters(maxCharacters);
    await this.repo.updateProcess(proc.id, patch);
    // Çalışıyorsa kapasite anında uygulanır.
    if (patch.maxCharacters !== undefined && this.isOnline(proc)) {
      await this.hub.sendCommand(proc.managerName, 'manager.setMaxCharacters', { value: proc.maxCharacters });
    }
    return proc;
  }

  // ---------------------------------------------------------------- Başlat / durdur

  require(id) {
    const proc = this.repo.findProcess(id);
    if (!proc) throw new ProcessError('Kayıt bulunamadı');
    return proc;
  }

  isRunning(proc) {
    return !!proc.pid && isAlive(proc.pid);
  }

  isOnline(proc) {
    return !!this.hub.managers.get(proc.managerName)?.online;
  }

  isPiped(managerName) {
    return this.pipedManagers.has(managerName);
  }

  async exclusive(id, work) {
    if (this.busy.has(id)) throw new ProcessError('Bu süreç üzerinde başka bir işlem sürüyor');
    this.busy.add(id);
    try {
      return await work();
    } finally {
      this.busy.delete(id);
    }
  }

  start(id) {
    return this.exclusive(id, () => this.startUnlocked(id));
  }

  async startUnlocked(id) {
    const proc = this.require(id);
    if (this.isRunning(proc)) throw new ProcessError('Süreç zaten çalışıyor');
    const build = this.repo.findBuild(proc.buildId);
    if (!build) throw new ProcessError('Sürecin EXE sürümü bulunamadı');
    const exe = this.buildPath(build);
    if (!fs.existsSync(exe)) throw new ProcessError(`EXE dosyası yok: ${exe}`);

    const child = spawn(exe, ['--service'], {
      cwd: this.buildsDir,
      env: { ...process.env, KO_MANAGER_CONFIG: JSON.stringify(this.managerConfig(proc)) },
      detached: true,
      stdio: ['ignore', 'pipe', 'pipe'],
      windowsHide: true,
    });

    await new Promise((resolve, reject) => {
      child.once('spawn', resolve);
      child.once('error', (err) => reject(new ProcessError(`Süreç başlatılamadı: ${err.message}`)));
    });
    this.pipedManagers.add(proc.managerName);
    pipeLines(child.stdout, (line) => console.log(`[${proc.managerName}] ${line}`));
    pipeLines(child.stderr, (line) => console.error(`[${proc.managerName}] ${line}`));
    child.unref();

    this.children.set(proc.id, child);
    const pid = child.pid;
    child.once('exit', (code) => {
      this.pipedManagers.delete(proc.managerName);
      const current = this.repo.findProcess(proc.id);
      if (current && current.pid === pid) this.markExited(current, code).catch((err) => console.error('[proc]', err.message));
    });

    await this.repo.updateProcess(proc.id, { pid, startedAt: Date.now(), runCount: (proc.runCount || 0) + 1 });
    console.log(`[proc] Başlatıldı: ${proc.managerName} (PID ${pid}, ${build.fileName})`);
    return proc;
  }

  stop(id) {
    return this.exclusive(id, () => this.stopUnlocked(id));
  }

  async stopUnlocked(id) {
    const proc = this.require(id);
    if (!this.isRunning(proc)) {
      await this.markExited(proc, null);
      return proc;
    }
    const pid = proc.pid;

    // Önce düzgün kapanma: Manager'a komut gönderilir, olmazsa süreç sonlandırılır.
    if (this.isOnline(proc)) await this.hub.sendCommand(proc.managerName, 'manager.shutdown', {});
    const deadline = Date.now() + STOP_TIMEOUT_MS;
    while (isAlive(pid) && Date.now() < deadline) await sleep(200);

    if (isAlive(pid)) {
      try {
        process.kill(pid);
      } catch { /* zaten kapanmış olabilir */ }
      const killDeadline = Date.now() + 3000;
      while (isAlive(pid) && Date.now() < killDeadline) await sleep(100);
    }
    if (isAlive(pid)) throw new ProcessError(`Süreç durdurulamadı (PID ${pid})`);

    const current = this.repo.findProcess(id);
    if (current?.pid === pid) await this.markExited(current, null);
    return proc;
  }

  restart(id) {
    return this.exclusive(id, async () => {
      await this.stopUnlocked(id);
      return this.startUnlocked(id);
    });
  }

  // Süreci güncel EXE sürümüne geçirir; çalışıyorsa yeniden başlatır.
  upgrade(id) {
    return this.exclusive(id, async () => {
      const proc = this.require(id);
      const build = await this.currentBuild();
      const wasRunning = this.isRunning(proc);
      if (proc.buildId !== build.id) {
        if (wasRunning) await this.stopUnlocked(id);
        await this.repo.updateProcess(proc.id, { buildId: build.id });
        if (wasRunning) await this.startUnlocked(id);
      }
      return proc;
    });
  }

  remove(id) {
    return this.exclusive(id, async () => {
      const proc = this.require(id);
      if (this.isRunning(proc)) await this.stopUnlocked(id);
      for (const character of this.repo.characters()) {
        if (character.manager === proc.managerName) {
          await this.repo.updateCharacter(character.id, { manager: null, activeProxyId: null }).catch(() => {});
        }
      }
      await this.repo.deleteProcess(proc.id);
      fs.rmSync(this.instanceDir(proc), { recursive: true, force: true });
      if (!this.hub.managers.get(proc.managerName)?.online) this.hub.forgetManager(proc.managerName);
    });
  }

  // ---------------------------------------------------------------- Görünüm

  systemStats() {
    // os.cpus() farkından toplam CPU kullanımı
    const cpus = os.cpus();
    const totals = cpus.reduce((acc, c) => {
      const t = c.times;
      acc.idle += t.idle;
      acc.total += t.user + t.nice + t.sys + t.idle + t.irq;
      return acc;
    }, { idle: 0, total: 0 });
    let cpuPercent = null;
    if (this.cpuSample) {
      const idle = totals.idle - this.cpuSample.idle;
      const total = totals.total - this.cpuSample.total;
      if (total > 0) cpuPercent = Math.round((1 - idle / total) * 1000) / 10;
    }
    this.cpuSample = totals;
    return {
      cpuPercent,
      cores: cpus.length,
      memoryTotal: os.totalmem(),
      memoryUsed: os.totalmem() - os.freemem(),
      hostname: os.hostname(),
      uptime: os.uptime(),
    };
  }

  managerStats(managerName) {
    const manager = this.hub.managers.get(managerName);
    if (!manager?.online) return null;
    const p = manager.status?.process || {};
    return {
      online: true,
      cpuPercent: typeof p.cpuPercent === 'number' ? p.cpuPercent : null,
      memoryBytes: typeof p.memoryBytes === 'number' ? p.memoryBytes : null,
      handles: p.handles ?? null,
      players: manager.status?.players?.length ?? 0,
      maxCharacters: manager.status?.maxCharacters ?? null,
      gameData: manager.status?.gameData || null,
      version: manager.info?.version || null,
      pid: manager.info?.pid || null,
      machine: manager.info?.machine || null,
      address: manager.address || null,
      connectedAt: manager.connectedAt || null,
    };
  }

  processView(proc, currentBuildId) {
    const build = this.repo.findBuild(proc.buildId);
    const running = this.isRunning(proc);
    const uptimeMs = running && proc.startedAt ? Date.now() - proc.startedAt : 0;
    return {
      id: proc.id,
      label: proc.label,
      managerName: proc.managerName,
      maxCharacters: proc.maxCharacters,
      running,
      pid: running ? proc.pid : null,
      startedAt: running ? proc.startedAt : null,
      uptimeMs,
      totalRuntimeMs: (proc.totalRuntimeMs || 0) + uptimeMs,
      runCount: proc.runCount,
      lastExitAt: proc.lastExitAt,
      lastExitCode: proc.lastExitCode,
      busy: this.busy.has(proc.id),
      build: build ? { id: build.id, fileName: build.fileName, label: build.label, path: this.buildPath(build), builtAt: build.builtAt } : null,
      isCurrentBuild: !!build && build.id === currentBuildId,
      stats: this.managerStats(proc.managerName),
      createdAt: proc.createdAt,
    };
  }

  async overview() {
    let current = null;
    let buildError = null;
    try {
      current = await this.currentBuild();
    } catch (err) {
      buildError = err.message;
    }

    const processes = this.repo.processes()
      .sort((a, b) => a.createdAt - b.createdAt)
      .map((p) => this.processView(p, current?.id));

    // Kayıtlı olmayan ama Web'e bağlı Manager'lar (elle başlatılmış veya başka makinede)
    const registeredNames = new Set(this.repo.processes().map((p) => p.managerName));
    const externals = [...this.hub.managers.values()]
      .filter((m) => m.online && !registeredNames.has(m.name))
      .map((m) => ({ managerName: m.name, stats: this.managerStats(m.name) }));

    const live = [...processes.filter((p) => p.stats), ...externals];
    const running = processes.filter((p) => p.running).length + externals.length;
    const sum = (key) => live.reduce((acc, p) => acc + (p.stats?.[key] || 0), 0);

    return {
      summary: {
        running,
        registered: processes.length,
        memoryBytes: sum('memoryBytes'),
        cpuPercent: Math.round(sum('cpuPercent') * 10) / 10,
        players: sum('players'),
      },
      system: this.systemStats(),
      currentBuild: current ? { id: current.id, fileName: current.fileName, label: current.label, builtAt: current.builtAt, size: current.size } : null,
      buildError,
      sourceExe: this.sourceExe,
      processes,
      externals,
    };
  }

  close() {
    clearInterval(this.monitor);
  }
}

function cleanMaxCharacters(value) {
  const n = Number(value);
  if (!Number.isInteger(n) || n < 0 || n > 1000) throw new ProcessError('Karakter sayısı 0-1000 arasında olmalı (0: sınırsız)');
  return n;
}

module.exports = { ProcessSupervisor, ProcessError };
