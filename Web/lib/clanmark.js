'use strict';

// Klan simgesi: sunucunun WIZ_KNIGHTS_PROCESS 0x23 ile gönderdiği istemci doku dosyası (NTF sürüm 3/4/7 ya da TGA)
// PNG'ye çevrilir. Çözücü eski ManagerApp ClanTexture.cpp'den: en fazla 64x64; NTF 7 RC4 ile şifrelidir
// (DXT tüm veri bir kerede, diğer biçimler satır satır). Biçimler: DXT1-5, D3DFORMAT 20/21/22/23/24/25/26/28.

const zlib = require('node:zlib');

const MAX = 64;
const RC4_KEY = Buffer.from('f50621617d2919715c818d9de9c9fd20', 'hex');
const DXT = { 0x31545844: 1, 0x32545844: 2, 0x33545844: 3, 0x34545844: 4, 0x35545844: 5 };
const RAW_BYTES = { 20: 3, 21: 4, 22: 4, 23: 2, 24: 2, 25: 2, 26: 2, 28: 1 };

function rc4(bytes) {
  const s = new Uint8Array(256);
  for (let i = 0; i < 256; i++) s[i] = i;
  for (let i = 0, j = 0; i < 256; i++) {
    j = (j + s[i] + RC4_KEY[i % 16]) & 255;
    [s[i], s[j]] = [s[j], s[i]];
  }
  for (let n = 0, i = 0, j = 0; n < bytes.length; n++) {
    i = (i + 1) & 255;
    j = (j + s[i]) & 255;
    [s[i], s[j]] = [s[j], s[i]];
    bytes[n] ^= s[(s[i] + s[j]) & 255];
  }
}

const rgb565 = (v) => [((v >> 11) & 31) * 255 / 31 | 0, ((v >> 5) & 63) * 255 / 63 | 0, (v & 31) * 255 / 31 | 0, 255];

function tga(b) {
  if (b.length < 18 || b[1] !== 0 || (b[2] !== 2 && b[2] !== 10) || (b[16] !== 24 && b[16] !== 32)) throw new Error('NTF ya da desteklenen TGA değil');
  const width = b.readUInt16LE(12), height = b.readUInt16LE(14);
  if (!width || !height || width > MAX || height > MAX) throw new Error('Geçersiz TGA boyutu');
  const rgba = Buffer.alloc(width * height * 4);
  const bytes = b[16] / 8;
  let at = 18 + b[0], p = 0;
  const get = () => {
    if (at + bytes > b.length) throw new Error('TGA kesik');
    const c = [b[at + 2], b[at + 1], b[at], bytes === 4 ? b[at + 3] : 255];
    at += bytes;
    return c;
  };
  const put = (c) => {
    if (p >= width * height) throw new Error('TGA taşması');
    let x = p % width, y = (p / width) | 0;
    if (!(b[17] & 32)) y = height - 1 - y;
    if (b[17] & 16) x = width - 1 - x;
    rgba.set(c, (y * width + x) * 4);
    p++;
  };
  while (p < width * height) {
    if (b[2] === 2) { put(get()); continue; }
    if (at >= b.length) throw new Error('TGA kesik');
    const packet = b[at++];
    let count = (packet & 127) + 1;
    if (packet & 128) { const c = get(); while (count--) put(c); } else while (count--) put(get());
  }
  return { width, height, rgba };
}

function decode(data) {
  let offset = -1;
  for (let i = 0; i + 20 <= Math.min(data.length, 4096); i++) {
    if (data[i] === 0x4e && data[i + 1] === 0x54 && data[i + 2] === 0x46 && [3, 4, 7].includes(data[i + 3])) {
      const w = data.readUInt32LE(i + 4), h = data.readUInt32LE(i + 8);
      if (w > 0 && h > 0 && w <= MAX && h <= MAX) { offset = i; break; }
    }
  }
  if (offset < 0) return tga(data);
  const version = data[offset + 3];
  const width = data.readUInt32LE(offset + 4), height = data.readUInt32LE(offset + 8), format = data.readUInt32LE(offset + 12);
  const payload = offset + 20 + (version === 4 ? 8 : 0);
  const dxt = DXT[format];
  if (!dxt && !RAW_BYTES[format]) throw new Error('Desteklenmeyen simge biçimi ' + format);
  const needed = dxt ? Math.ceil(width / 4) * Math.ceil(height / 4) * (dxt === 1 ? 8 : 16) : width * height * RAW_BYTES[format];
  if (payload + needed > data.length) throw new Error('Simge verisi kesik');
  const px = Buffer.from(data.subarray(payload, payload + needed));
  if (version === 7) {
    if (dxt) rc4(px);
    else for (let y = 0, stride = needed / height; y < height; y++) rc4(px.subarray(y * stride, (y + 1) * stride));
  }
  const rgba = Buffer.alloc(width * height * 4);
  const put = (x, y, c) => { if (x < width && y < height) rgba.set(c, (y * width + x) * 4); };
  if (dxt) {
    let cursor = 0;
    for (let by = 0; by < height; by += 4) {
      for (let bx = 0; bx < width; bx += 4) {
        const block = px.subarray(cursor, cursor + (dxt === 1 ? 8 : 16));
        cursor += dxt === 1 ? 8 : 16;
        const alpha = new Array(16).fill(255);
        let color = 0;
        if (dxt === 2 || dxt === 3) {
          for (let i = 0; i < 16; i++) alpha[i] = ((block[i >> 1] >> ((i % 2) * 4)) & 15) * 17;
          color = 8;
        } else if (dxt === 4 || dxt === 5) {
          const a = [block[0], block[1], 0, 0, 0, 0, 0, 0];
          if (a[0] > a[1]) for (let i = 1; i <= 6; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7 | 0;
          else {
            for (let i = 1; i <= 4; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5 | 0;
            a[6] = 0;
            a[7] = 255;
          }
          let bits = 0n;
          for (let i = 0; i < 6; i++) bits |= BigInt(block[2 + i]) << BigInt(i * 8);
          for (let i = 0; i < 16; i++) alpha[i] = a[Number((bits >> BigInt(i * 3)) & 7n)];
          color = 8;
        }
        const c0 = block.readUInt16LE(color), c1 = block.readUInt16LE(color + 2);
        const cs = [rgb565(c0), rgb565(c1), [0, 0, 0, 255], [0, 0, 0, 255]];
        if (c0 > c1 || dxt !== 1) {
          for (let j = 0; j < 3; j++) {
            cs[2][j] = (2 * cs[0][j] + cs[1][j]) / 3 | 0;
            cs[3][j] = (cs[0][j] + 2 * cs[1][j]) / 3 | 0;
          }
        } else {
          for (let j = 0; j < 3; j++) cs[2][j] = (cs[0][j] + cs[1][j]) / 2 | 0;
          cs[3] = [0, 0, 0, 0];
        }
        const bits = block.readUInt32LE(color + 4);
        for (let i = 0; i < 16; i++) {
          const c = cs[(bits >>> (i * 2)) & 3].slice();
          if (dxt !== 1) c[3] = alpha[i];
          if ((dxt === 2 || dxt === 4) && c[3]) for (let j = 0; j < 3; j++) c[j] = Math.min(255, c[j] * 255 / c[3] | 0);
          put(bx + (i % 4), by + (i >> 2), c);
        }
      }
    }
  } else {
    let cursor = 0;
    for (let y = 0; y < height; y++) {
      for (let x = 0; x < width; x++) {
        let c = [0, 0, 0, 255];
        let v;
        switch (format) {
          case 20: case 21: case 22:
            c = [px[cursor + 2], px[cursor + 1], px[cursor], 255];
            cursor += 3;
            if (format !== 20) { if (format === 21) c[3] = px[cursor]; cursor++; }
            break;
          case 23: c = rgb565(px.readUInt16LE(cursor)); cursor += 2; break;
          case 24: case 25:
            v = px.readUInt16LE(cursor); cursor += 2;
            c = [((v >> 10) & 31) * 255 / 31 | 0, ((v >> 5) & 31) * 255 / 31 | 0, (v & 31) * 255 / 31 | 0, format === 24 || v & 0x8000 ? 255 : 0];
            break;
          case 26:
            v = px.readUInt16LE(cursor); cursor += 2;
            c = [((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, (v >> 12) * 17];
            break;
          case 28: c = [255, 255, 255, px[cursor++]]; break;
        }
        put(x, y, c);
      }
    }
  }
  return { width, height, rgba };
}

const CRC_TABLE = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c;
  }
  return t;
})();

function crc32(buf) {
  let c = -1;
  for (const b of buf) c = CRC_TABLE[(c ^ b) & 255] ^ (c >>> 8);
  return (c ^ -1) >>> 0;
}

function chunk(type, body) {
  const head = Buffer.alloc(8);
  head.writeUInt32BE(body.length, 0);
  head.write(type, 4, 'ascii');
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(Buffer.concat([head.subarray(4), body])), 0);
  return Buffer.concat([head, body, crc]);
}

function png({ width, height, rgba }) {
  const raw = Buffer.alloc((width * 4 + 1) * height);
  for (let y = 0; y < height; y++) rgba.copy(raw, y * (width * 4 + 1) + 1, y * width * 4, (y + 1) * width * 4);
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr.set([8, 6, 0, 0, 0], 8);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr), chunk('IDAT', zlib.deflateSync(raw)), chunk('IEND', Buffer.alloc(0))]);
}

// Ham doku dosyası -> PNG baytları (çözülemezse hata fırlatır)
function toPng(data) {
  return png(decode(Buffer.isBuffer(data) ? data : Buffer.from(data)));
}

module.exports = { toPng, decode };
