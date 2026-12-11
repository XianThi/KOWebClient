'use strict';

// Geçilmez alanlar: harita (bake anahtarı) başına dikdörtgenler [x1, z1, x2, z2]. Web saklar (Data.db'nin yanındaki
// NavigationBlocks/blocks.json), Manager'lara navigation.blocks ile gönderir; Manager rotalarda bu alanlardan geçmez.

const fs = require('fs');
const path = require('path');

const MAX_AREAS = 128;

class NavigationBlocks {
  constructor({ dir, hub }) {
    this.file = path.join(dir, 'blocks.json');
    this.hub = hub;
    this.data = {};
    try {
      const parsed = JSON.parse(fs.readFileSync(this.file, 'utf8'));
      if (parsed && typeof parsed === 'object') this.data = parsed;
    } catch { /* ilk kullanım: dosya yok */ }
  }

  get(key) {
    return this.data[String(key)] || [];
  }

  // Doğrulanmış alanları kaydeder ve tüm çevrimiçi Manager'lara gönderir
  async set(key, areas) {
    const k = Number(key);
    if (!Number.isInteger(k) || k <= 0 || k > 100000) throw new Error('Geçersiz harita anahtarı');
    if (!Array.isArray(areas) || areas.length > MAX_AREAS) throw new Error(`Haritada en fazla ${MAX_AREAS} geçilmez alan olabilir`);
    const clean = areas.map((a) => {
      if (!Array.isArray(a) || a.length !== 4 || !a.every((v) => Number.isFinite(Number(v)) && Number(v) >= 0 && Number(v) <= 6553.5)) {
        throw new Error('Geçilmez alan [x1, z1, x2, z2] olmalı');
      }
      const [x1, z1, x2, z2] = a.map((v) => Math.round(Number(v) * 10) / 10);
      const r = [Math.min(x1, x2), Math.min(z1, z2), Math.max(x1, x2), Math.max(z1, z2)];
      if (r[2] - r[0] < 1 || r[3] - r[1] < 1) throw new Error('Daha geniş bir alan çizin');
      return r;
    });
    if (clean.length) this.data[String(k)] = clean;
    else delete this.data[String(k)];
    fs.mkdirSync(path.dirname(this.file), { recursive: true });
    const tmp = `${this.file}.tmp`;
    fs.writeFileSync(tmp, JSON.stringify(this.data));
    fs.renameSync(tmp, this.file);
    return this.pushAll();
  }

  // Bir Manager'a (bağlanınca) ya da hepsine gönderir; eski Manager'lar komutu tanımaz, hata yok sayılır
  async push(managerName) {
    try {
      const r = await this.hub.sendCommand(managerName, 'navigation.blocks', { blocks: this.data });
      return !!r?.ok;
    } catch {
      return false;
    }
  }

  async pushAll() {
    const names = [...this.hub.managers.values()].filter((m) => m.online).map((m) => m.name);
    const results = await Promise.all(names.map((n) => this.push(n)));
    return { managers: names.length, applied: results.filter(Boolean).length };
  }
}

module.exports = { NavigationBlocks };
