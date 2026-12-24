'use strict';

// Grup İçi Takas & Otomatik Noah Dengeleme Orkestratörü (1298/1299 ve USKO uyumlu):
// - İki güvenli mod destekler:
//   1) 'town'    (Kasabada Güvenli): İkisi de Town atar -> kasabada takas -> önceki farm konumuna döner & botu devam ettirir.
//   2) 'inplace' (Yerinde Hızlı):    Pot ve Priest Heal açık kalır, yalnız saldırı 3-4 sn durur (HP >= %80 ve < 5 m).
// - Hem elle (Noah + opsiyonel çanta eşyası) hem otomatik Noah dengeleme (policy.autoNoah) için ortak kullanılır.

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const memberKey = (manager, player) => `${String(manager || '').trim()}\n${String(player || '').trim()}`;

function posOf(w) {
  const p = w?.position;
  if (Array.isArray(p) && p.length >= 3) {
    const x = Number(p[0]), z = Number(p[2]);
    if (Number.isFinite(x) && Number.isFinite(z)) return { x, z };
  } else if (p && typeof p === 'object') {
    const x = Number(p.x), z = Number(p.z);
    if (Number.isFinite(x) && Number.isFinite(z)) return { x, z };
  }
  return null;
}

function dist(a, b) {
  if (!a || !b) return Infinity;
  return Math.hypot(a.x - b.x, a.z - b.z);
}

function hpPct(player) {
  const hp = Number(player?.info?.hp || 0);
  const maxHp = Number(player?.info?.maxHp || 0);
  if (maxHp <= 0) return 100;
  return Math.round((hp / maxHp) * 100);
}

class GroupTradeService {
  constructor({ repo, hub, automation }) {
    this.repo = repo;
    this.hub = hub;
    this.automation = automation;
    this.activeMembers = new Set(); // memberKey
    this.activeGroups = new Set(); // groupId
    this.cooldownUntil = new Map(); // memberKey -> timestamp ms
    this.history = []; // son 30 takas kaydı
    this.timer = null;
  }

  start() {
    if (this.timer) return;
    this.timer = setInterval(() => {
      this.tickAutoNoah().catch((err) => console.warn(`[grup-takas] oto-noah hatası: ${err.message}`));
    }, 15000);
    if (typeof this.timer.unref === 'function') this.timer.unref();
  }

  stop() {
    if (this.timer) {
      clearInterval(this.timer);
      this.timer = null;
    }
  }

  record(entry) {
    this.history.unshift({ at: new Date().toISOString(), ...entry });
    if (this.history.length > 30) this.history.length = 30;
  }

  recentHistory(groupId = null) {
    if (!groupId) return this.history.slice(0, 20);
    return this.history.filter((h) => h.groupId === groupId).slice(0, 20);
  }

  livePlayer(managerName, playerName) {
    const m = this.hub.managers.get(managerName);
    if (!m?.online || !m.status?.players) return null;
    return m.status.players.find((p) => p.name === playerName) || null;
  }

  async act(managerName, playerName, action, args = {}) {
    return this.hub.sendCommand(managerName, 'player.action', { name: playerName, action, args });
  }

  async waitUntil(predicate, timeoutMs, intervalMs = 250) {
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const val = predicate();
      if (val) return val;
      await sleep(intervalMs);
    }
    return null;
  }

  async walkNear(from, to, maxDist = 2.0, timeoutMs = 12000) {
    // Önce alıcıyı durdur ki kaçmasın
    await this.act(to.manager, to.player, 'move.stop', {}).catch(() => {});
    const pFrom = this.livePlayer(from.manager, from.player);
    const pTo = this.livePlayer(to.manager, to.player);
    const a = posOf(pFrom?.world), b = posOf(pTo?.world);
    if (!a || !b) return false;
    if (dist(a, b) <= maxDist) {
      await this.act(from.manager, from.player, 'move.stop', {}).catch(() => {});
      return true;
    }
    await this.act(from.manager, from.player, 'move.to', { x: b.x, z: b.z });
    const reached = await this.waitUntil(() => {
      const pf = this.livePlayer(from.manager, from.player);
      const pt = this.livePlayer(to.manager, to.player);
      const af = posOf(pf?.world), bt = posOf(pt?.world);
      if (!af || !bt || pf?.world?.dead || pt?.world?.dead) return false;
      return dist(af, bt) <= maxDist;
    }, timeoutMs, 250);
    // Hareket paketinin takası iptal etmemesi için mutlaka durdur ve sunucuda oturmasını bekle
    await Promise.all([
      this.act(from.manager, from.player, 'move.stop', {}).catch(() => {}),
      this.act(to.manager, to.player, 'move.stop', {}).catch(() => {}),
    ]);
    await sleep(500);
    return !!reached;
  }

  // Tek bir karakter çifti arasında güvenli takas (Noah ve/veya çanta eşyası)
  async transfer({ groupId = null, from, to, coins = 0, items = [], mode = 'town', auto = false, skipFromTown = false, skipFromReturn = false }) {
    const fromKey = memberKey(from.manager, from.player);
    const toKey = memberKey(to.manager, to.player);
    if (fromKey === toKey) throw new Error('Gönderen ve alıcı aynı karakter olamaz');
    const cleanCoins = Math.max(0, Math.floor(Number(coins) || 0));
    const cleanItems = Array.isArray(items)
      ? items.filter((it) => it && (Number.isInteger(Number(it.slot)) || Number(it.itemId) > 0))
      : [];
    if (cleanCoins <= 0 && !cleanItems.length) throw new Error('Aktarılacak Noah veya eşya belirtilmeli');
    const cleanMode = mode === 'inplace' ? 'inplace' : 'town';

    if (this.activeMembers.has(fromKey) || this.activeMembers.has(toKey)) {
      throw new Error('Karakterlerden biri şu an başka bir takas işleminde');
    }

    const pFrom0 = this.livePlayer(from.manager, from.player);
    const pTo0 = this.livePlayer(to.manager, to.player);
    if (!pFrom0 || pFrom0.stage !== 'InGame') throw new Error(`Gönderen oyunda değil: ${from.player}`);
    if (!pTo0 || pTo0.stage !== 'InGame') throw new Error(`Alıcı oyunda değil: ${to.player}`);
    if (pFrom0.world?.dead || pTo0.world?.dead) throw new Error('Ölü karakter ile takas yapılamaz');

    const fromName = pFrom0.info?.characterName || from.player;
    const toName = pTo0.info?.characterName || to.player;
    if (pFrom0.world?.zone !== pTo0.world?.zone) {
      throw new Error(`Farklı haritalardalar (${pFrom0.world?.zoneName || pFrom0.world?.zone} / ${pTo0.world?.zoneName || pTo0.world?.zone})`);
    }
    if (cleanCoins > Number(pFrom0.info?.gold || 0)) {
      throw new Error(`Gönderende yeterli Noah yok (${Number(pFrom0.info?.gold || 0).toLocaleString('tr-TR')})`);
    }

    const posFrom0 = posOf(pFrom0.world);
    const posTo0 = posOf(pTo0.world);
    if (cleanMode === 'inplace') {
      const hpF = hpPct(pFrom0), hpT = hpPct(pTo0);
      if (hpF < 80 || hpT < 80) {
        throw new Error(`Yerinde takas için her iki karakterin HP >= %80 olmalı (${fromName}: %${hpF}, ${toName}: %${hpT})`);
      }
      if (auto && dist(posFrom0, posTo0) > 8.0) {
        throw new Error('Yerinde oto takas için karakterler 8 m içinde olmalı');
      }
    }

    this.activeMembers.add(fromKey);
    this.activeMembers.add(toKey);
    const fromWasRunning = !!pFrom0.world?.assistant?.running;
    const toWasRunning = !!pTo0.world?.assistant?.running;
    let tradeOpened = false;
    let origToRequests = null;

    try {
      // 0) Alıcının varsayılan trade.autoDecline ayarının grup içi takası reddetmemesi için geçici izin ver
      if (this.automation) {
        const toServer = String(pTo0.info?.zone || '').split(' / ')[0].trim();
        const toSettings = this.automation.settingsFor(toServer || 'default', toName);
        if (toSettings?.requests) {
          origToRequests = JSON.parse(JSON.stringify(toSettings.requests));
          const tempReq = JSON.parse(JSON.stringify(toSettings.requests));
          const allowed = Array.isArray(tempReq.trade?.allowedNames) ? [...tempReq.trade.allowedNames] : [];
          if (!allowed.some((n) => String(n).toLowerCase() === fromName.toLowerCase())) allowed.push(fromName);
          tempReq.trade = { ...(tempReq.trade || {}), autoAccept: true, autoDecline: false, allowedNames: allowed };
          await this.act(to.manager, to.player, 'requests.configure', { policy: tempReq }).catch(() => {});
        }
      }
      // 1) Yalnızca saldırıyı duraklat (HP/MP iksir ve Priest Heal çalışmaya devam eder)
      if (fromWasRunning) await this.act(from.manager, from.player, 'assistant.stop', {}).catch(() => {});
      if (toWasRunning) await this.act(to.manager, to.player, 'assistant.stop', {}).catch(() => {});

      // 2) Mod'a göre güvenli buluşma
      if (cleanMode === 'town') {
        await Promise.all([
          this.act(from.manager, from.player, 'move.stop', {}).catch(() => {}),
          this.act(to.manager, to.player, 'move.stop', {}).catch(() => {}),
        ]);
        const townCalls = [this.act(to.manager, to.player, 'player.town', {})];
        if (!skipFromTown) townCalls.unshift(this.act(from.manager, from.player, 'player.town', {}));
        const townRes = await Promise.all(townCalls);
        const tFrom = skipFromTown ? { ok: true } : townRes[0];
        const tTo = skipFromTown ? townRes[0] : townRes[1];
        if (!tFrom?.ok) throw new Error(`Gönderen Town atamadı: ${tFrom?.error || 'bilinmeyen hata'}`);
        if (!tTo?.ok) throw new Error(`Alıcı Town atamadı: ${tTo?.error || 'bilinmeyen hata'}`);
        // Town 1 sn gecikmeli gönderilir; ikisinin de ışınlanmasını bekle (en fazla 10 sn)
        await sleep(1600);
        await this.waitUntil(() => {
          const pf = this.livePlayer(from.manager, from.player);
          const pt = this.livePlayer(to.manager, to.player);
          const af = posOf(pf?.world), bt = posOf(pt?.world);
          if (!af || !bt) return false;
          if (dist(af, bt) <= 4.0) return true;
          return (skipFromTown || dist(af, posFrom0) > 12) && dist(bt, posTo0) > 12;
        }, 8500, 300);
        await sleep(800);
        const near = await this.walkNear(from, to, 2.0, 12000);
        if (!near) {
          const dNow = dist(posOf(this.livePlayer(from.manager, from.player)?.world), posOf(this.livePlayer(to.manager, to.player)?.world));
          throw new Error(`Kasabada karakterler 5 m içine yaklaşamadı (mesafe: ${Number.isFinite(dNow) ? dNow.toFixed(1) + ' m' : '?'})`);
        }
      } else {
        const near = await this.walkNear(from, to, 2.0, auto ? 6000 : 12000);
        if (!near) {
          const dNow = dist(posOf(this.livePlayer(from.manager, from.player)?.world), posOf(this.livePlayer(to.manager, to.player)?.world));
          throw new Error(`Takas için 5 m içine yaklaşılamadı (mesafe: ${Number.isFinite(dNow) ? dNow.toFixed(1) + ' m' : '?'})`);
        }
      }

      // 3) Takas isteği gönder (mesafe 5 m sınırında takılırsa bir kez daha 1.5 m'ye yaklaşıp tekrar dene)
      let reqRes = await this.act(from.manager, from.player, 'trade.request', { name: toName });
      if (!reqRes?.ok && /5 m|çevrede değil/i.test(reqRes?.error || '')) {
        await sleep(400);
        await this.walkNear(from, to, 1.5, 8000);
        reqRes = await this.act(from.manager, from.player, 'trade.request', { name: toName });
      }
      if (!reqRes?.ok) throw new Error(reqRes?.error || 'Takas isteği gönderilemedi');
      tradeOpened = true;

      // 4) Alıcıda incoming veya (oto-kabul ile) doğrudan open bekle; reddedildiyse hemen çık
      const toReady = await this.waitUntil(() => {
        const pt = this.livePlayer(to.manager, to.player);
        const pf = this.livePlayer(from.manager, from.player);
        const phT = pt?.world?.trade?.phase;
        const phF = pf?.world?.trade?.phase;
        if (phT === 'incoming' || phT === 'open') return phT;
        if (phF === 'open') return 'open';
        if (phF === 'cancelled' || phF === 'failed') return `err:${pf?.world?.trade?.lastResult || 'takas reddedildi'}`;
        return null;
      }, 8000, 200);
      if (!toReady) throw new Error('Alıcıya takas isteği ulaşmadı');
      if (String(toReady).startsWith('err:')) throw new Error(String(toReady).slice(4));

      if (toReady === 'incoming') {
        const rep = await this.act(to.manager, to.player, 'trade.reply', { accept: true });
        if (!rep?.ok) throw new Error(rep?.error || 'Takas kabul edilemedi');
      }

      // 5) Gönderende takas penceresi 'open' olsun
      const fromOpen = await this.waitUntil(() => {
        const pf = this.livePlayer(from.manager, from.player);
        return pf?.world?.trade?.phase === 'open';
      }, 6000, 200);
      if (!fromOpen) throw new Error('Takas penceresi açılamadı');

      // 6) Noah ve/veya eşyaları ekle
      if (cleanCoins > 0) {
        const addCoin = await this.act(from.manager, from.player, 'trade.add', { coins: cleanCoins });
        if (!addCoin?.ok) throw new Error(addCoin?.error || 'Noah takasa eklenemedi');
        await sleep(350);
      }
      for (const it of cleanItems) {
        const args = {};
        if (it.slot !== undefined && it.slot !== null && it.slot !== '') args.slot = Number(it.slot);
        if (Number(it.itemId) > 0) args.itemId = Number(it.itemId);
        if (Number(it.count) > 0) args.count = Number(it.count);
        const addIt = await this.act(from.manager, from.player, 'trade.add', args);
        if (!addIt?.ok) throw new Error(addIt?.error || 'Eşya takasa eklenemedi');
        await sleep(350);
      }

      // 7) İki taraf da onayla (decide)
      const decFrom = await this.act(from.manager, from.player, 'trade.decide', {});
      if (!decFrom?.ok) throw new Error(decFrom?.error || 'Gönderen takası onaylayamadı');
      await sleep(300);

      const ptNow = this.livePlayer(to.manager, to.player);
      const toPhase = ptNow?.world?.trade?.phase;
      if (toPhase === 'open') {
        const decTo = await this.act(to.manager, to.player, 'trade.decide', {});
        if (!decTo?.ok) throw new Error(decTo?.error || 'Alıcı takası onaylayamadı');
      }

      // 8) Tamamlanmayı bekle
      const doneState = await this.waitUntil(() => {
        const pf = this.livePlayer(from.manager, from.player);
        const pt = this.livePlayer(to.manager, to.player);
        const phF = pf?.world?.trade?.phase;
        const phT = pt?.world?.trade?.phase;
        if (phF === 'done' || phT === 'done') return 'done';
        if (phF === 'failed' || phT === 'failed') return 'failed';
        if (phF === 'cancelled' || phT === 'cancelled') return 'cancelled';
        return null;
      }, 10000, 250);

      if (doneState !== 'done') {
        throw new Error(doneState === 'failed' ? 'Takas başarısız (envanter dolu veya ağırlık aşımı)' : 'Takas tamamlanamadı');
      }
      tradeOpened = false;

      // 9) Town modunda önceki farm konumuna geri yürüt (toplu dağıtımda gönderen son aktarımda döner)
      if (cleanMode === 'town') {
        if (!skipFromReturn && posFrom0) await this.act(from.manager, from.player, 'move.to', { x: posFrom0.x, z: posFrom0.z }).catch(() => {});
        if (posTo0) await this.act(to.manager, to.player, 'move.to', { x: posTo0.x, z: posTo0.z }).catch(() => {});
      }

      const msg = `${fromName} → ${toName}: ${cleanCoins > 0 ? `${cleanCoins.toLocaleString('tr-TR')} Noah` : ''}${cleanItems.length ? `${cleanCoins > 0 ? ' + ' : ''}${cleanItems.length} eşya` : ''} (${cleanMode === 'town' ? 'Kasaba' : 'Yerinde'})`;
      this.record({ groupId, from: fromName, to: toName, coins: cleanCoins, items: cleanItems.length, mode: cleanMode, auto, ok: true, message: msg });
      return { ok: true, message: msg, from: fromName, to: toName, coins: cleanCoins, items: cleanItems.length, mode: cleanMode };
    } catch (err) {
      if (tradeOpened) {
        await Promise.all([
          this.act(from.manager, from.player, 'trade.cancel', {}).catch(() => {}),
          this.act(to.manager, to.player, 'trade.cancel', {}).catch(() => {}),
        ]);
      }
      this.record({ groupId, from: fromName, to: toName, coins: cleanCoins, items: cleanItems.length, mode: cleanMode, auto, ok: false, message: err.message });
      throw err;
    } finally {
      // Alıcının orijinal takas isteği politikasını geri yükle
      if (origToRequests) {
        await this.act(to.manager, to.player, 'requests.configure', { policy: origToRequests }).catch(() => {});
      }
      // Duraklatılan botları geri başlat
      if (fromWasRunning) await this.act(from.manager, from.player, 'assistant.start', {}).catch(() => {});
      if (toWasRunning) await this.act(to.manager, to.player, 'assistant.start', {}).catch(() => {});
      this.activeMembers.delete(fromKey);
      this.activeMembers.delete(toKey);
    }
  }

  // Grup içi Noah dengeleme (elle "Şimdi Dengele" veya otomatik timer ile)
  async balanceGroupNoah(groupId, opts = {}) {
    const group = this.repo.findGroup(groupId);
    if (!group) throw new Error('Grup bulunamadı');
    if (this.activeGroups.has(groupId)) return { ok: false, skipped: true, reason: 'Grup için takas zaten sürüyor', transfers: [] };

    const cfg = group.policy?.autoNoah || {};
    const auto = !!opts.auto;
    const mode = opts.mode || cfg.mode || 'town';
    const minGold = Math.max(0, Number(opts.minGold ?? cfg.minGold ?? 50000));
    const targetGold = Math.max(minGold + 1000, Number(opts.targetGold ?? cfg.targetGold ?? 200000));
    const donorReserve = Math.max(0, Number(opts.donorReserve ?? cfg.donorReserve ?? 350000));
    const cooldownMs = Math.max(15000, Number(cfg.cooldownSec ?? 90) * 1000);

    const now = Date.now();
    const candidates = [];
    for (const m of group.members || []) {
      const p = this.livePlayer(m.manager, m.player);
      if (!p || p.stage !== 'InGame' || p.world?.dead) continue;
      if (p.world?.services?.busy) continue;
      const key = memberKey(m.manager, m.player);
      if (this.activeMembers.has(key)) continue;
      const ph = p.world?.trade?.phase;
      if (ph && !['idle', 'done', 'cancelled', 'failed'].includes(ph)) continue;
      candidates.push({
        key,
        manager: m.manager,
        player: m.player,
        characterName: p.info?.characterName || m.player,
        gold: Number(p.info?.gold || 0),
        zone: p.world?.zone ?? null,
        pos: posOf(p.world),
        hpPct: hpPct(p),
      });
    }

    const needy = candidates
      .filter((c) => c.gold < minGold && (!auto || now >= (this.cooldownUntil.get(c.key) || 0)))
      .sort((a, b) => a.gold - b.gold);
    const donors = candidates
      .filter((c) => c.gold > donorReserve + 10000 && (!auto || now >= (this.cooldownUntil.get(c.key) || 0)))
      .sort((a, b) => b.gold - a.gold);

    if (!needy.length || !donors.length) {
      return { ok: true, transfers: [], message: !needy.length ? 'Eşik altında Noah\'ı olan üye yok' : 'Fazla Noah\'ı olan gönderen üye yok' };
    }

    this.activeGroups.add(groupId);
    const transfers = [];
    const donorTownDone = new Set();
    try {
      for (let i = 0; i < needy.length; i++) {
        const rec = needy[i];
        const donor = donors.find((d) => {
          if (d.key === rec.key) return false;
          if (d.zone !== rec.zone) return false;
          if (d.gold - donorReserve < 10000) return false;
          if (mode === 'inplace') {
            if (d.hpPct < 80 || rec.hpPct < 80) return false;
            if (auto && dist(d.pos, rec.pos) > 8.0) return false;
          }
          return true;
        });
        if (!donor) continue;
        const needed = Math.max(0, targetGold - rec.gold);
        const available = Math.max(0, donor.gold - donorReserve);
        const amount = Math.min(needed, available);
        if (amount < 5000) continue;

        const hasMoreForSameDonor = !auto && needy.slice(i + 1).some((r) => r.zone === donor.zone && donor.gold - amount - donorReserve >= 10000);
        const skipFromTown = mode === 'town' && donorTownDone.has(donor.key);
        this.cooldownUntil.set(rec.key, Date.now() + cooldownMs);
        this.cooldownUntil.set(donor.key, Date.now() + cooldownMs);
        try {
          const res = await this.transfer({
            groupId, from: donor, to: rec, coins: amount, mode, auto,
            skipFromTown,
            skipFromReturn: mode === 'town' && hasMoreForSameDonor,
          });
          if (mode === 'town') donorTownDone.add(donor.key);
          donor.gold -= amount;
          rec.gold += amount;
          transfers.push(res);
          // Otomatik modda her döngüde grup başına en fazla 1 aktarım yap (sakin & güvenli)
          if (auto) break;
        } catch (err) {
          transfers.push({ ok: false, from: donor.characterName, to: rec.characterName, coins: amount, error: err.message });
          if (auto) break;
        }
      }
      return {
        ok: transfers.some((t) => t.ok) || transfers.length === 0,
        transfers,
        message: transfers.length
          ? `${transfers.filter((t) => t.ok).length}/${transfers.length} aktarım tamamlandı`
          : 'Uygun gönderen/alıcı çifti bulunamadı (aynı harita / HP / mesafe koşulu)',
      };
    } finally {
      this.activeGroups.delete(groupId);
    }
  }

  async tickAutoNoah() {
    for (const group of this.repo.groups()) {
      if (!group.policy?.autoNoah?.enabled) continue;
      if (this.activeGroups.has(group.id)) continue;
      await this.balanceGroupNoah(group.id, { auto: true }).catch(() => {});
    }
  }
}

module.exports = { GroupTradeService };
