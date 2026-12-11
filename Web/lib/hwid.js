// hwidGenerator.js
const crypto = require('crypto');

// UUIDv4 formatında rastgele HWID
function randomHwidV4() {
    const b = crypto.randomBytes(16);
    // Versiyon 4
    b[6] = (b[6] & 0x0f) | 0x40;
    // Variant RFC 4122
    b[8] = (b[8] & 0x3f) | 0x80;
    const hex = b.toString('hex');
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
}

// Sizin orijinal format (versiyon/variant yok)
function randomHwidLegacy() {
    const hex = crypto.randomBytes(16).toString('hex');
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16)}`;
}

// Daha "gerçekçi" HWID: donanım kimliği gibi görünmesi için
// 16 byte yerine makine kimliği tarzı (örn. Windows MachineGuid formatı)
function randomMachineGuid() {
    // Windows MachineGuid: xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx (küçük harf hex, versiyon yok)
    return randomHwidLegacy().toLowerCase();
}

// 32 karakterlik düz hex (bazı HWID sistemleri böyle bekler)
function randomHwidHex32() {
    return crypto.randomBytes(16).toString('hex');
}

// 64 karakterlik hex (SHA-256 tarzı)
function randomHwidHex64() {
    return crypto.randomBytes(32).toString('hex');
}

if (require.main === module) {
    console.log('UUIDv4:      ', randomHwidV4());
    console.log('Legacy:      ', randomHwidLegacy());
    console.log('MachineGuid: ', randomMachineGuid());
    console.log('Hex32:       ', randomHwidHex32());
    console.log('Hex64:       ', randomHwidHex64());
}

module.exports = {
    randomHwidV4,
    randomHwidLegacy,
    randomMachineGuid,
    randomHwidHex32,
    randomHwidHex64,
};