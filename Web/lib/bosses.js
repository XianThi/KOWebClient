'use strict';

// Filo-Geneli Boss Radarı & Respawn Takipçisi (1298 uyumlu):
// - Tüm bağlı Manager'ların status yayınındaki world.bosses (canlı tespit) ve world.bossKills (ölüm) kayıtlarını toplar.
// - Aynı boss'u gören birden fazla karakter varsa tekilleştirir (30 sn dedup).
// - Ölüm kayıtlarını SQLite boss_kills tablosunda kalıcı saklar; yeniden doğum geri sayımını hesaplar.

const BOSS_DB = [
  { name: 'Kekurikekukaka', zone: 'Moradon', respawnSec: 3600 },
  { name: 'Hyde', zone: 'El Morad / Luferson', respawnSec: 14400 },
  { name: 'Antares', zone: 'El Morad / Luferson', respawnSec: 14400 },
  { name: 'Attila', zone: 'El Morad / Luferson', respawnSec: 14400 },
  { name: 'Bone Collector', zone: 'Delos / Colony Zone', respawnSec: 14400 },
  { name: 'Shaula', zone: 'Eslant / Colony Zone', respawnSec: 16000 },
  { name: 'Lesath', zone: 'Eslant / Colony Zone', respawnSec: 16000 },
  { name: 'Samma', zone: 'Eslant / Colony Zone', respawnSec: 16000 },
  { name: 'Javana', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Barkirra', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Barkk', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Bach', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Duke', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Bishop', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Lobo', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Lupus', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Lycaon', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Orc Bandit Leader', zone: 'Colony Zone', respawnSec: 16000 },
  { name: 'Ultima', zone: 'Bifrost / Colony Zone', respawnSec: 20000 },
  { name: 'Dragon Tooth', zone: 'Eslant', respawnSec: 21600 },
  { name: 'Deruvish Founder', zone: 'Eslant', respawnSec: 21600 },
  { name: 'Harpy Queen', zone: 'Eslant', respawnSec: 21600 },
  { name: 'Troll King', zone: 'Eslant', respawnSec: 21600 },
  { name: 'Snake Queen', zone: 'Eslant', respawnSec: 21600 },
  { name: 'Talos', zone: 'Eslant', respawnSec: 28800 },
  { name: 'Isiloon', zone: 'Delos', respawnSec: 32000 },
];

const BOSS_MAP = new Map(BOSS_DB.map((b) => [b.name.toLowerCase(), b]));

function lookupBoss(name) {
  const clean = String(name || '').trim();
  if (!clean) return null;
  const lower = clean.toLowerCase();
  if (BOSS_MAP.has(lower)) return BOSS_MAP.get(lower);
  for (const b of BOSS_DB) {
    if (lower.includes(b.name.toLowerCase()) || b.name.toLowerCase().includes(lower)) return b;
  }
  return null;
}

class BossTracker {
  constructor({ repo, hub }) {
    this.repo = repo;
    this.hub = hub;
    this.liveMap = new Map();       // `${zone}|${id}` -> live record
    this.lastKillSeq = new Map();   // `${manager}\n${player}` -> last seen seq
    this.recentKills = new Map();   // `${nameLower}|${zone}` -> killedAt ms (30s dedup)

    if (hub?.statusHooks) {
      hub.statusHooks.push((managerName, status) => this.onStatus(managerName, status));
    }
  }

  onStatus(managerName, status) {
    const players = Array.isArray(status?.players) ? status.players : [];
    const now = Date.now();

    for (const p of players) {
      if (p.stage !== 'InGame' || !p.world) continue;
      const world = p.world;
      const zone = Number(world.zone || 0);
      const zoneName = String(world.zoneName || (zone ? `Bölge ${zone}` : ''));
      const observer = String(p.characterName || p.name || '');

      // 1. Canlı boss tespitleri
      const bosses = Array.isArray(world.bosses) ? world.bosses : [];
      for (const b of bosses) {
        if (!b || !b.id) continue;
        const key = `${zone}|${b.id}`;
        const meta = lookupBoss(b.name);
        this.liveMap.set(key, {
          id: Number(b.id),
          ssid: Number(b.ssid || 0),
          name: String(b.name || `Boss #${b.ssid || b.id}`),
          zone,
          zoneName: zoneName || meta?.zone || '',
          x: Number(b.x || 0),
          z: Number(b.z || 0),
          respawnSec: meta?.respawnSec || 14400,
          observer,
          manager: managerName,
          player: String(p.name || ''),
          seenAt: now,
        });
      }

      // 2. Boss ölüm olayları
      const kills = Array.isArray(world.bossKills) ? world.bossKills : [];
      if (kills.length > 0) {
        const pKey = `${managerName}\n${p.name}`;
        let prevSeq = this.lastKillSeq.get(pKey) || 0;
        let maxSeq = prevSeq;
        for (const k of kills) {
          const seq = Number(k?.seq || 0);
          if (seq <= prevSeq) continue;
          if (seq > maxSeq) maxSeq = seq;
          this.recordAutoKill({
            id: Number(k.id || 0),
            name: String(k.name || `Boss #${k.ssid || k.id}`),
            zone: String(k.zoneName || (k.zone ? `Bölge ${k.zone}` : zoneName)),
            zoneId: Number(k.zone || zone),
            x: Number(k.x || 0),
            z: Number(k.z || 0),
            observer,
          }, now);
        }
        if (maxSeq > prevSeq) this.lastKillSeq.set(pKey, maxSeq);
      }
    }

    // 15 sn boyunca görülmeyen canlı boss kayıtlarını temizle
    for (const [k, v] of this.liveMap) {
      if (now - v.seenAt > 15000) this.liveMap.delete(k);
    }
  }

  recordAutoKill(kill, now = Date.now()) {
    const meta = lookupBoss(kill.name);
    const name = meta ? meta.name : kill.name;
    const zone = kill.zone || meta?.zone || '';
    const dedupKey = `${name.toLowerCase()}|${zone.toLowerCase()}`;
    const lastAt = this.recentKills.get(dedupKey) || 0;
    if (now - lastAt < 30000) return null;
    this.recentKills.set(dedupKey, now);

    // Canlı listeden düşür
    if (kill.id && kill.zoneId !== undefined) {
      this.liveMap.delete(`${kill.zoneId}|${kill.id}`);
    }

    const respawnSec = meta?.respawnSec || 14400;
    return this.repo.createBossKill({
      name,
      zone,
      x: Number(kill.x || 0),
      z: Number(kill.z || 0),
      killedAt: now,
      respawnSec,
      source: 'auto',
      observer: String(kill.observer || ''),
    });
  }

  addManualKill(body) {
    const rawName = String(body?.name || '').trim();
    if (!rawName || rawName.length > 80) throw new Error('Boss adı 1-80 karakter olmalı');
    const meta = lookupBoss(rawName);
    const name = meta ? meta.name : rawName;
    const zone = String(body?.zone ?? meta?.zone ?? '').trim();
    const respawnSec = Math.max(60, Math.min(172800, Math.round(Number(body?.respawnSec ?? meta?.respawnSec ?? 14400))));
    const killedAt = Number(body?.killedAt) > 0 ? Number(body.killedAt) : Date.now();
    return this.repo.createBossKill({
      name,
      zone,
      x: Number(body?.x || 0),
      z: Number(body?.z || 0),
      killedAt,
      respawnSec,
      source: 'manual',
      observer: String(body?.observer || 'Manuel'),
    });
  }

  deleteKill(id) {
    return this.repo.deleteBossKill(id);
  }

  snapshot(now = Date.now()) {
    // 15 sn eski canlı kayıtları temizle
    const live = [];
    for (const [k, v] of this.liveMap) {
      if (now - v.seenAt > 15000) {
        this.liveMap.delete(k);
        continue;
      }
      live.push(v);
    }
    live.sort((a, b) => b.seenAt - a.seenAt);

    // Respawn süresi 15 dakikadan fazla geçmiş kayıtları listeden gizle (ve temizle)
    const tracked = [];
    for (const row of this.repo.bossKills()) {
      const respawnAt = Number(row.killedAt) + Number(row.respawnSec) * 1000;
      const remainingSec = Math.round((respawnAt - now) / 1000);
      if (remainingSec < -900) {
        try { this.repo.deleteBossKill(row.id); } catch { /* yoksay */ }
        continue;
      }
      tracked.push({
        id: row.id,
        name: row.name,
        zone: row.zone,
        x: row.x,
        z: row.z,
        killedAt: row.killedAt,
        respawnSec: row.respawnSec,
        respawnAt,
        remainingSec,
        source: row.source,
        observer: row.observer,
      });
    }
    tracked.sort((a, b) => a.remainingSec - b.remainingSec);
    const soon = tracked.filter((t) => t.remainingSec <= 600);

    return { live, soon, tracked, db: BOSS_DB };
  }
}

module.exports = { BossTracker, BOSS_DB, lookupBoss };
